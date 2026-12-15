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

#include "Desktop/Spreadsheet.hpp"
#include "Desktop/DirectoryListing.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Script/Number.hpp"
#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/AllocatedView.hpp"
#include <initializer_list>

namespace desktop {

using namespace gui;
using filesystem::IFile;
using filesystem::OpenMode;
using filesystem::Status;

namespace {

// The text with a leading '/' and no surrounding blanks.
bool normalize(StringView in, String* out) {
  uint64_t from = 0, to = in.size();
  while (from < to && in[from] == ' ') ++from;
  while (to > from && in[to - 1] == ' ') --to;
  out->clear();
  if (from == to) return true;
  if (in[from] != '/' && !out->push_back('/')) [[unlikely]] return false;
  return out->append(in.substr(from, to - from));
}

using spreadsheet::FileFormat;
using BookStatus = spreadsheet::Status;

// The Open dialog's kinds of file, every spreadsheet first; the Save As dialog's, one for each format people save in (the first is what a new workbook is;
// templates and macro-enabled workbooks keep their format, or get it from the extension that is typed).
const FileDialog::Filter kOpenFilters[] = {
    {"All Spreadsheets", "xlsx;xlsm;xltx;xltm;xlsb;xls;xlt;xlr;ods;ots;sxc;fods;xml;csv;tsv;tab;txt;slk;sylk;dif;html;htm;xhtml;dbf;wk1;wks"},
    {"Excel Workbooks", "xlsx;xlsm;xltx;xltm;xlsb;xls;xlt;xlr"},
    {"Excel 2003 XML Spreadsheets", "xml"},
    {"OpenDocument Spreadsheets", "ods;ots;fods;sxc"},
    {"Text with Separators", "csv;tsv;tab;txt"},
    {"Web Pages", "html;htm;xhtml"},
    {"SYLK and Data Interchange", "slk;sylk;dif"},
    {"dBASE Tables", "dbf"},
    {"Lotus 1-2-3 Worksheets", "wk1;wks"},
    {"All Files", "*"},
};
const FileDialog::Filter kSaveFilters[] = {
    {"Excel Workbook", "xlsx"},
    {"Excel 97-2003 Workbook", "xls"},
    {"Excel Binary Workbook", "xlsb"},
    {"Excel 2003 XML Spreadsheet", "xml"},
    {"OpenDocument Spreadsheet", "ods"},
    {"Comma Separated Values", "csv"},
    {"Tab Separated Values", "tsv"},
    {"Web Page", "html;htm"},
    {"SYLK", "slk"},
    {"Data Interchange Format", "dif"},
    {"dBASE Table", "dbf"},
    {"Lotus 1-2-3 Worksheet", "wk1"},
};
static_assert(sizeof(kOpenFilters) / sizeof(kOpenFilters[0]) <= FileDialog::kMaxFilters);
static_assert(sizeof(kSaveFilters) / sizeof(kSaveFilters[0]) <= FileDialog::kMaxFilters);

bool is_text(FileFormat format) { return format == FileFormat::Csv || format == FileFormat::Tsv; }

// A workbook with one empty sheet (empty when there is no memory for it).
UniquePointer<spreadsheet::Workbook> new_book(allocators::IAllocator& allocator) {
  auto book = UniquePointer<spreadsheet::Workbook>::make(allocator, allocator);
  if (book && !book->add_sheet(StringView())) [[unlikely]] book.reset();
  return book;
}

// "A1:B3" for cells.
bool range_name(const spreadsheet::CellRange& range, String* out) {
  spreadsheet::Reference ref;
  ref.c0 = range.c0, ref.r0 = range.r0, ref.c1 = range.c1, ref.r1 = range.r1;
  ref.area = !range.single();
  out->clear();
  return spreadsheet::append_reference(out, ref);
}

bool is_formula_text(StringView text, bool* array) {
  StringView formula;
  return spreadsheet::formula_of(text, &formula, array);
}

uint32_t g_sheets = 0;   // numbers the new sheets: "Sheet 1", "Sheet 2"...

}  // namespace

bool Spreadsheet::is_sheet_name(StringView path) {
  const StringView name = name_of(path);
  FileFormat format;
  if (name.empty() || name[0] == '.' || !spreadsheet::format_for_name(name, &format)) return false;
  return format != FileFormat::Html && format != FileFormat::ExcelXml && !name_has_extension(name, "txt");
}

spreadsheet::Sheet& Spreadsheet::sheet() { return book_ && book_->sheet_count() ? book_->sheet(book_->active()) : none_; }

void Spreadsheet::View::measure() {
  constexpr uint32_t kMoreColumns = 26, kMoreRows = 100, kLeastColumns = 52, kLeastRows = 1000;
  uint32_t columns, rows;
  owner_.sheet().used_extent(&columns, &rows);
  const uint32_t sized = owner_.sheet().width_count();
  columns = (columns > sized ? columns : sized) + kMoreColumns;
  rows += kMoreRows;
  columns = columns < kLeastColumns ? kLeastColumns : columns;
  rows = rows < kLeastRows ? kLeastRows : rows;
  columns_ = columns < spreadsheet::kColumns ? columns : spreadsheet::kColumns;
  rows_ = rows < spreadsheet::kRows ? rows : spreadsheet::kRows;
}

Spreadsheet::Spreadsheet(allocators::IAllocator& allocator)
    : DocumentFrame(allocator, "Spreadsheet", "Sheet", &g_sheets),
      book_(new_book(allocator)),
      none_(allocator),
      view_(*this),
      menu_(allocator),
      formula_panel_(allocator),
      status_bar_(allocator),
      name_box_(allocator),
      status_(allocator),
      summary_(allocator),
      formula_(allocator),
      sheets_(allocator),
      grid_(allocator),
      cell_menu_(allocator),
      undo_(allocator),
      redo_(allocator),
      copied_(allocator) {
  set_bounds({100, 50, 640, 420});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);

  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&Spreadsheet::on_menu_opening, this));
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New", {&Spreadsheet::on_new, this}, "Ctrl+N");
    open_item_ = file->add_item("Open...", {&Spreadsheet::on_open, this}, "Ctrl+O");
    save_item_ = file->add_item("Save", {&Spreadsheet::on_save, this}, "Ctrl+S");
    save_as_item_ = file->add_item("Save As...", {&Spreadsheet::on_save_as, this}, "Ctrl+Shift+S");
    file->add_separator();
    file->add_item("Exit", {&Spreadsheet::on_close, this});   // (the sheet goes with its window, so this is Exit and not Close)
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    undo_item_ = edit->add_item("Undo", {&Spreadsheet::on_undo, this}, "Ctrl+Z");
    redo_item_ = edit->add_item("Redo", {&Spreadsheet::on_redo, this}, "Ctrl+Y");
    edit->add_separator();
    cut_item_ = edit->add_item("Cut", {&Spreadsheet::on_cut, this}, "Ctrl+X");
    edit->add_item("Copy", {&Spreadsheet::on_copy, this}, "Ctrl+C");
    paste_item_ = edit->add_item("Paste", {&Spreadsheet::on_paste, this}, "Ctrl+V");
    delete_item_ = edit->add_item("Delete", {&Spreadsheet::on_delete, this}, "Del");
    edit->add_separator();
    edit->add_item("Select All", {&Spreadsheet::on_select_all, this}, "Ctrl+A");
    select_array_item_ = edit->add_item("Select Array", {&Spreadsheet::on_select_array, this});
    edit->add_separator();
    enter_array_item_ = edit->add_item("Enter Array Formula", {&Spreadsheet::on_enter_array, this}, "Ctrl+Shift+Enter");
  }
  if (Menu* sheet = menu_.add_menu("Sheet")) {
    previous_item_ = sheet->add_item("Previous Sheet", {&Spreadsheet::on_previous_sheet, this}, "Ctrl+PgUp");
    next_item_ = sheet->add_item("Next Sheet", {&Spreadsheet::on_next_sheet, this}, "Ctrl+PgDn");
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Spreadsheet", {&Spreadsheet::on_about, this});

  formula_panel_.set_style(PanelStyle::Transparent);
  formula_panel_.set_dock(DockStyle::Top);
  formula_panel_.set_size(0, 26);
  formula_panel_.set_padding(Insets::all(1));
  name_box_.set_dock(DockStyle::Left);
  name_box_.set_size(64, 0);
  formula_.set_dock(DockStyle::Fill);
  formula_.on_changed(Handler::immediate(&Spreadsheet::on_formula_changed, this));
  sheets_.set_dock(DockStyle::Right);
  sheets_.set_size(140, 0);
  sheets_.set_visible(false);   // (shown when there is more than one sheet)
  sheets_.on_selection_changed(Handler::immediate(&Spreadsheet::on_sheet_picked, this));
  formula_panel_.add(&name_box_);
  formula_panel_.add(&sheets_);
  formula_panel_.add(&formula_);

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  summary_.set_dock(DockStyle::Right);
  summary_.set_size(330, 0);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&summary_);
  status_bar_.add(&status_);

  grid_.set_dock(DockStyle::Fill);
  grid_.set_model(&view_);
  grid_.on_selection_changed(Handler::immediate(&Spreadsheet::on_selection, this));
  grid_.on_edit_requested(Handler::immediate(&Spreadsheet::on_edit_requested, this));
  grid_.on_clear_requested(Handler::immediate(&Spreadsheet::on_delete, this));
  grid_.on_copy_requested(Handler::immediate(&Spreadsheet::on_copy, this));
  grid_.on_cut_requested(Handler::immediate(&Spreadsheet::on_cut, this));
  grid_.on_paste_requested(Handler::immediate(&Spreadsheet::on_paste, this));
  grid_.on_column_resized(Handler::immediate(&Spreadsheet::on_column_resized, this));

  // The cells' own menu: the transfer commands, then the others (the same commands as in the Edit menu).
  ctx_cut_ = cell_menu_.add_item("Cut", {&Spreadsheet::on_cut, this});
  cell_menu_.add_item("Copy", {&Spreadsheet::on_copy, this});
  ctx_paste_ = cell_menu_.add_item("Paste", {&Spreadsheet::on_paste, this});
  ctx_delete_ = cell_menu_.add_item("Delete", {&Spreadsheet::on_delete, this});
  cell_menu_.add_separator();
  cell_menu_.add_item("Select All", {&Spreadsheet::on_select_all, this});
  ctx_select_array_ = cell_menu_.add_item("Select Array", {&Spreadsheet::on_select_array, this});
  cell_menu_.on_opening(Handler::immediate(&Spreadsheet::on_menu_opening, this));
  grid_.set_context_menu(&cell_menu_);

  add(&menu_);
  add(&formula_panel_);
  add(&status_bar_);
  add(&grid_);  // Fill goes last
  show_active();
  update_summary();
  update_menus();
  say("Type to fill a cell. A formula starts with an equals sign.");
}

// The items that cannot work right now are disabled instead of answering with a message.
void Spreadsheet::update_menus() {
  const kernel::Clipboard* clip = clipboard();
  const bool can_paste = clip && clip->has_text();
  if (open_item_) open_item_->set_enabled(can_open());
  if (save_item_) save_item_->set_enabled(can_save());
  if (save_as_item_) save_as_item_->set_enabled(can_open());
  if (undo_item_) undo_item_->set_enabled(editing_ || can_undo());   // (while a cell is being typed in, Undo drops what was typed)
  if (redo_item_) redo_item_->set_enabled(!editing_ && can_redo());
  if (paste_item_) paste_item_->set_enabled(can_paste);
  if (ctx_paste_) ctx_paste_->set_enabled(can_paste);
  // (some of the cells of an array formula cannot be taken out of it; while a cell is being typed in, these are about the text)
  spreadsheet::CellRange array;
  bool braces = false;
  const bool whole = editing_ || !sheet().cuts_array(selection());
  const bool in_array = !editing_ && sheet().array_at(grid_.active_column(), grid_.active_row(), &array);
  for (MenuItem* item : {cut_item_, delete_item_, ctx_cut_, ctx_delete_})
    if (item) item->set_enabled(whole);
  for (MenuItem* item : {select_array_item_, ctx_select_array_})
    if (item) item->set_enabled(in_array);
  if (enter_array_item_) enter_array_item_->set_enabled(is_formula_text(formula_.text(), &braces));
  if (previous_item_) previous_item_->set_enabled(active_sheet() > 0);
  if (next_item_) next_item_->set_enabled(active_sheet() + 1 < sheet_count());
}

void Spreadsheet::on_menu_opening(void* self, Control&) { static_cast<Spreadsheet*>(self)->update_menus(); }
void Spreadsheet::on_undo(void* self, Control&) { static_cast<Spreadsheet*>(self)->undo(); }
void Spreadsheet::on_redo(void* self, Control&) { static_cast<Spreadsheet*>(self)->redo(); }
void Spreadsheet::on_enter_array(void* self, Control&) { (void)static_cast<Spreadsheet*>(self)->enter_array(); }
void Spreadsheet::on_select_array(void* self, Control&) { static_cast<Spreadsheet*>(self)->select_array(); }
void Spreadsheet::on_about(void* self, Control&) {
  static_cast<Spreadsheet*>(self)->show_about("Spreadsheet works with tables of numbers, text and formulas. It is part of TheoryCraftOS.");
}

// --- Undo -----------------------------------------------------------------------------------------------------------------------------------------------

// Starts remembering a change at the end of `history`.
bool Spreadsheet::begin_step(History* history) {
  auto step = UniquePointer<Step>::make(allocator(), allocator());
  if (!step) [[unlikely]] return false;
  step->sheet = active_sheet();
  step->column = grid_.active_column();
  step->row = grid_.active_row();
  return history->push_back(util::move(step));
}

// The cell is about to change: what is in it now goes into the last step.
bool Spreadsheet::record(History* history, uint32_t column, uint32_t row) {
  if (history->count() == 0) return false;
  Step& step = *(*history)[history->count() - 1];
  OldCell cell(allocator());
  cell.column = column;
  cell.row = row;
  cell.format = sheet().format(column, row);
  cell.part = sheet().array_at(column, row, &cell.array) && !cell.array.begins_at(column, row);
  if (!cell.part && !cell.text.assign(sheet().text(column, row))) [[unlikely]] return false;
  step.bytes += sizeof(OldCell) + cell.text.size();
  return step.cells.push_back(util::move(cell));
}

// The oldest steps are forgotten while there are too many or they hold too much; one is always kept.
void Spreadsheet::end_step(History* history) {
  uint64_t bytes = 0;
  for (const auto& step : history->view()) bytes += step->bytes;
  while (history->count() > 1 && (history->count() > kMaxUndoSteps || bytes > kMaxUndoBytes)) {
    bytes -= (*history)[0]->bytes;
    (void)history->remove_at(0);
  }
}

// Around every change to the cells: the change can then be taken back, and what was undone before it can no longer be made again.
void Spreadsheet::begin_change() {
  redo_.clear();
  if (!begin_step(&undo_)) [[unlikely]] undo_.clear();   // (half of the history would put back the wrong cells)
}

void Spreadsheet::put(uint32_t column, uint32_t row, StringView text) { put(column, row, text, sheet().format(column, row)); }

void Spreadsheet::remember(uint32_t column, uint32_t row) {
  if (undo_.count() != 0 && !record(&undo_, column, row)) [[unlikely]] undo_.clear();
}

void Spreadsheet::put(uint32_t column, uint32_t row, StringView text, uint16_t format) {
  spreadsheet::CellRange array;
  if (sheet().array_at(column, row, &array)) {
    for (uint32_t r = array.r0; r <= array.r1; ++r)
      for (uint32_t c = array.c0; c <= array.c1; ++c) remember(c, r);
    sheet().remove_array(column, row);
  }
  remember(column, row);
  if (sheet().format(column, row) != format) (void)sheet().set_format(column, row, format);
  if (!sheet().set_text(column, row, text)) [[unlikely]] say("There is not enough memory for that.");
}

void Spreadsheet::put_format(uint32_t column, uint32_t row, uint16_t format) {
  if (sheet().format(column, row) == format) return;
  remember(column, row);
  (void)sheet().set_format(column, row, format);
}

// (the range must not cut another array formula)
void Spreadsheet::put_array(const spreadsheet::CellRange& range, StringView text) {
  for (uint32_t r = range.r0; r <= range.r1; ++r)
    for (uint32_t c = range.c0; c <= range.c1; ++c) remember(c, r);
  if (!sheet().set_array(range, text)) [[unlikely]] say("There is not enough memory for that.");
}

void Spreadsheet::clear_cells(uint32_t c0, uint32_t r0, uint32_t c1, uint32_t r1) {
  for (uint32_t c = c0, r = r0; sheet().next_cell(&c, &r) && r <= r1;) {
    if (c > c1) {
      c = c0;
      ++r;
    } else if (c < c0) {
      c = c0;
    } else {
      put(c++, r, StringView());
    }
  }
}

void Spreadsheet::end_change() {
  end_step(&undo_);
  changed();
}

void Spreadsheet::forget_history() {
  undo_.clear();
  redo_.clear();
}

// Puts back what the newest step of `from` holds, after remembering the same cells as they are now in `to`.
bool Spreadsheet::swap_with(History* from, History* to) {
  if (from->count() == 0) return false;
  const UniquePointer<Step> step = util::move((*from)[from->count() - 1]);
  (void)from->remove_at(from->count() - 1);
  show_sheet(step->sheet);
  bool kept = begin_step(to), put_back = true;
  for (const OldCell& cell : step->cells.view()) kept = kept && record(to, cell.column, cell.row);
  // (a step has all the cells of every array formula it changed)
  for (const OldCell& cell : step->cells.view()) sheet().remove_array(cell.column, cell.row);
  for (uint64_t i = step->cells.count(); i > 0; --i) {   // (backwards: the first record of a cell is the one to end with)
    const OldCell& cell = step->cells[i - 1];
    sheet().remove_array(cell.column, cell.row);   // (that a later record has just put there)
    (void)sheet().set_format(cell.column, cell.row, cell.format);
    const bool several = !cell.part && !cell.array.single();
    put_back = (several ? sheet().set_array(cell.array, cell.text.view()) : sheet().set_text(cell.column, cell.row, cell.text.view())) && put_back;
  }
  if (!put_back) [[unlikely]] say("There is not enough memory for that.");
  if (step->resized >= 0) {
    const uint32_t column = static_cast<uint32_t>(step->resized);
    if (kept) {
      Step& back = *(*to)[to->count() - 1];
      back.resized = step->resized;
      back.width = sheet().column_width(column);
    }
    (void)sheet().set_column_width(column, step->width);
    widths_changed_ = true;
    grid_.set_column_widths(sheet().column_widths());
  }
  if (!kept) [[unlikely]] to->clear();
  end_step(to);
  changed();
  grid_.select(step->column, step->row);
  return true;
}

void Spreadsheet::on_column_resized(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  const uint32_t column = s->grid_.resized_column();
  s->begin_change();
  if (s->undo_.count() != 0) {
    Step& step = *s->undo_[s->undo_.count() - 1];
    step.resized = static_cast<int32_t>(column);
    step.width = static_cast<uint32_t>(s->grid_.resized_from());
  }
  (void)s->sheet().set_column_width(column, static_cast<uint32_t>(s->grid_.column_width(column)));
  s->widths_changed_ = true;
  s->end_change();
}

bool Spreadsheet::undo() {
  if (editing_) {   // text being typed is not in the sheet yet: taking it back is dropping it
    cancel_edit();
    return true;
  }
  if (!swap_with(&undo_, &redo_)) return false;
  say("Took back the last change.");
  return true;
}

bool Spreadsheet::redo() {
  if (editing_ || !swap_with(&redo_, &undo_)) return false;
  say("Made the change again.");
  return true;
}

// --- Sheets ---------------------------------------------------------------------------------------------------------------------------------------------

void Spreadsheet::take_book(UniquePointer<spreadsheet::Workbook> book) {
  cancel_edit();
  book_ = util::move(book);
  widths_changed_ = false;
  forget_history();
  copied_.clear();
  copy_sequence_ = 0;   // (formats and places of the workbook that is gone)
  fill_sheet_list();
  sheet_shown();
  if (Window* w = window()) w->set_focus(&grid_);   // (typing goes into the cells, not onto the end of the first one's text)
}

void Spreadsheet::fill_sheet_list() {
  updating_ = true;
  sheets_.clear_items();
  for (uint32_t i = 0; i < sheet_count(); ++i) (void)sheets_.add_item(book_->sheet_name(i));
  sheets_.set_selected_index(static_cast<int32_t>(active_sheet()));
  updating_ = false;
  if (sheets_.visible() != (sheet_count() > 1)) {
    sheets_.set_visible(sheet_count() > 1);
    formula_panel_.layout();
  }
}

// The grid shows another sheet from its start.
void Spreadsheet::sheet_shown() {
  grid_.set_column_widths(sheet().column_widths());
  view_.measure();
  grid_.model_changed();
  grid_.select(0, 0);
  changed();
}

void Spreadsheet::show_sheet(uint32_t index) {
  if (index >= sheet_count() || index == active_sheet()) return;
  if (!finish_edit()) {
    updating_ = true;
    sheets_.set_selected_index(static_cast<int32_t>(active_sheet()));
    updating_ = false;
    return;
  }
  book_->set_active(index);
  updating_ = true;
  sheets_.set_selected_index(static_cast<int32_t>(index));
  updating_ = false;
  sheet_shown();
}

void Spreadsheet::on_sheet_picked(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  if (!s->updating_ && s->sheets_.selected_index() >= 0) s->show_sheet(static_cast<uint32_t>(s->sheets_.selected_index()));
}
void Spreadsheet::on_previous_sheet(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  if (s->active_sheet() > 0) s->show_sheet(s->active_sheet() - 1);
}
void Spreadsheet::on_next_sheet(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  s->show_sheet(s->active_sheet() + 1);
}

// --- Cells ----------------------------------------------------------------------------------------------------------------------------------------------

// Calls function(column, row) for the cells of the selection that hold something.
template <class Function>
void Spreadsheet::for_selected_cells(Function&& function) {
  const uint32_t left = grid_.selection_left(), right = grid_.selection_right(), bottom = grid_.selection_bottom();
  for (uint32_t c = left, r = grid_.selection_top(); sheet().next_cell(&c, &r) && r <= bottom;) {
    if (c > right) {
      c = left;
      ++r;
    } else if (c < left) {
      c = left;
    } else {
      function(c++, r);
    }
  }
}

// A date is a number in a cell that shows it as one: it is edited as "2024-05-01", "2024-05-01 12:30:00" or "12:30:00".
void Spreadsheet::text_to_edit(uint32_t column, uint32_t row, String* out) {
  using spreadsheet::FormatKind;
  const StringView text = sheet().text(column, row);
  out->clear();
  double value = 0;
  spreadsheet::DateTime when;
  const FormatKind kind = book_ ? spreadsheet::format_kind(book_->format(sheet().format(column, row))) : FormatKind::Number;
  const bool date = kind == FormatKind::Date || kind == FormatKind::DateTime || kind == FormatKind::Time;
  if (!date || !spreadsheet::Sheet::parse_number(text, &value) || value < 0 || !spreadsheet::date_of(value, &when) || (kind != FormatKind::Time && value < 1) || (kind == FormatKind::Time && value >= 1)) {
    (void)out->assign(text);
    return;
  }
  const bool whole = value == static_cast<double>(static_cast<uint64_t>(value));
  if (!spreadsheet::append_formatted(out, kind == FormatKind::Time ? "hh:mm:ss" : whole ? "yyyy-mm-dd" : "yyyy-mm-dd hh:mm:ss", value)) [[unlikely]] (void)out->assign(text);
}

// The cells of an array formula change together or not at all.
bool Spreadsheet::refuse_part(const spreadsheet::CellRange& range) {
  spreadsheet::CellRange array;
  if (!sheet().cuts_array(range, &array)) return false;
  String cells(allocator());
  (void)range_name(array, &cells);
  notify(NoticeKind::Error, "The cells %1 hold one array formula and can only be changed together. Choose Edit > Select Array first.", cells.view());
  return true;
}

void Spreadsheet::select_array() {
  spreadsheet::CellRange array;
  if (editing_ || !sheet().array_at(grid_.active_column(), grid_.active_row(), &array)) return;
  grid_.select(array.c0, array.r0);
  grid_.select(array.c1, array.r1, true);
}

bool Spreadsheet::enter_array() {
  const uint32_t column = editing_ ? edit_column_ : grid_.active_column(), row = editing_ ? edit_row_ : grid_.active_row();
  String typed(allocator()), cells(allocator());
  bool braces = false;
  if (!typed.assign(formula_.text())) [[unlikely]] return false;
  if (!is_formula_text(typed.view(), &braces)) return commit_edit();   // (a number or text is entered as always)
  spreadsheet::CellRange range = selection(), array;
  const bool in_array = sheet().array_at(column, row, &array);
  if (in_array && array.contains(range)) range = array;
  if (refuse_part(range)) return false;
  if (range.count() > spreadsheet::Sheet::kMaxArrayCells) {
    notify(NoticeKind::Error, "One array formula cannot fill that many cells. Select fewer of them and try again.");
    return false;
  }
  editing_ = false;
  grid_.stop_editing();
  if (!braces && (!typed.assign("{") || !typed.append(formula_.text()) || !typed.push_back('}'))) [[unlikely]] {
    say("There is not enough memory for that.");
    show_active();
    return false;
  }
  (void)range_name(range, &cells);
  if (!(sheet().text(column, row).equals(typed.view()) && (in_array ? array == range : range.single()))) {
    begin_change();
    // (as for any formula: a date would show as a number in a cell without a format)
    const uint16_t format = book_ ? book_->add_format(spreadsheet::format_of_result(allocator(), typed.view())) : uint16_t{0};
    put_array(range, typed.view());
    for (uint32_t r = range.r0; format != 0 && r <= range.r1; ++r)
      for (uint32_t c = range.c0; c <= range.c1; ++c)
        if (sheet().format(c, r) == 0) put_format(c, r, format);
    end_step(&undo_);
    String message(allocator());
    format_message(&message, "Entered the array formula in %1.", cells.view());
    say(message.view());
  }
  changed();
  if (Window* w = window()) w->set_focus(&grid_);
  return true;
}

// Keeps what was typed, if it is something else than what the cell holds.
bool Spreadsheet::enter(uint32_t column, uint32_t row, StringView typed) {
  String before(allocator());
  text_to_edit(column, row, &before);
  if (before.view().equals(typed)) return true;
  spreadsheet::CellRange array;
  if (sheet().array_at(column, row, &array)) {
    bool braces = false;
    if (!is_formula_text(typed, &braces) || !braces) return false;
    begin_change();   // (still an array formula, braces and all: it is the formula of all its cells)
    put_array(array, typed);
    end_step(&undo_);
    return true;
  }
  begin_change();
  double serial = 0;
  String number(allocator());
  if (book_ && spreadsheet::is_date_kind(spreadsheet::format_kind(book_->format(sheet().format(column, row)))) && spreadsheet::parse_iso_date(typed, &serial)) {
    script::number_to_string(serial, &number);
    put(column, row, number.view());
  } else {
    // A date would show as the number of its day in a cell without a format.
    uint16_t format = sheet().format(column, row);
    if (book_ && format == 0) format = book_->add_format(spreadsheet::format_of_result(allocator(), typed));
    put(column, row, typed, format);
  }
  end_step(&undo_);
  return true;
}

void Spreadsheet::show_active() {
  String address(allocator());
  spreadsheet::Sheet::column_name(grid_.active_column(), &address);
  address.append_uint(grid_.active_row() + 1);
  name_box_.set_text(address.view());
  if (!editing_) {
    updating_ = true;
    String text(allocator());
    text_to_edit(grid_.active_column(), grid_.active_row(), &text);
    formula_.set_text(text.view());
    updating_ = false;
  }
}

// The sums of the numbers among the selected cells, when more than one cell is selected.
void Spreadsheet::update_summary() {
  if (grid_.single_cell_selected()) {
    summary_.set_text(StringView());
    return;
  }
  double sum = 0;
  uint32_t count = 0;
  for_selected_cells([&](uint32_t c, uint32_t r) {
    double d;
    if (!sheet().number(c, r, &d)) return;
    sum += d;
    ++count;
  });
  String text(allocator()), counted(allocator()), total(allocator()), average(allocator());
  counted.append_uint(count);
  if (count) {
    spreadsheet::Sheet::format_number(sum, &total);
    spreadsheet::Sheet::format_number(sum / count, &average);
    format_message(&text, "Count: %1   Sum: %2   Average: %3", counted.view(), total.view(), average.view());
  } else {
    format_message(&text, "Count: %1", counted.view());
  }
  summary_.set_text(text.view());
}

// The cells changed: everything that shows them is brought up to date.
void Spreadsheet::changed() {
  view_.measure();
  grid_.model_changed();
  show_active();
  update_summary();
  update_menus();
}

void Spreadsheet::on_selection(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  // Moving on to another cell while typing keeps what was typed (in the cell it was typed in).
  if (s->editing_ && (s->grid_.active_column() != s->edit_column_ || s->grid_.active_row() != s->edit_row_)) {
    s->editing_ = false;
    s->grid_.stop_editing();
    if (!s->enter(s->edit_column_, s->edit_row_, s->formula_.text()))
      s->notify(NoticeKind::Error, "What you typed was not kept: the cell is part of an array formula. To change that, press Ctrl+Shift+Enter after typing it.");
    s->changed();
    return;
  }
  s->show_active();
  s->update_summary();
}

void Spreadsheet::begin_edit(char first) {
  if (editing_) {   // an edit is already open (the focus came back to the grid): the character goes on the end of it
    if (first) {
      String text(allocator());
      text.assign(formula_.text());
      text.push_back(first);
      updating_ = true;
      formula_.set_text(text.view());
      updating_ = false;
      grid_.set_edit_text(formula_.text());
    }
    if (Window* w = window()) w->set_focus(&formula_);
    return;
  }
  edit_column_ = grid_.active_column();
  edit_row_ = grid_.active_row();
  editing_ = true;
  updating_ = true;
  String text(allocator());
  if (first) (void)text.push_back(first);
  else text_to_edit(edit_column_, edit_row_, &text);
  formula_.set_text(text.view());
  updating_ = false;
  grid_.set_edit_text(formula_.text());
  if (Window* w = window()) w->set_focus(&formula_);
}

void Spreadsheet::on_edit_requested(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  s->begin_edit(s->grid_.edit_request_char());
}

// The formula bar changed: when the user did it, an edit has started.
void Spreadsheet::on_formula_changed(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  if (s->updating_) return;
  if (!s->editing_) {
    s->edit_column_ = s->grid_.active_column();
    s->edit_row_ = s->grid_.active_row();
    s->editing_ = true;
  }
  s->grid_.set_edit_text(s->formula_.text());
}

bool Spreadsheet::commit_edit() {
  if (!editing_) return false;
  if (!enter(edit_column_, edit_row_, formula_.text())) {
    spreadsheet::CellRange array;
    String cells(allocator());
    if (sheet().array_at(edit_column_, edit_row_, &array)) (void)range_name(array, &cells);
    notify(NoticeKind::Error, "The cells %1 hold one array formula and can only be changed together. Type a formula and press Ctrl+Shift+Enter, or press Esc.", cells.view());
    return false;
  }
  editing_ = false;
  grid_.stop_editing();
  changed();
  return true;
}

void Spreadsheet::cancel_edit() {
  if (!editing_) return;
  editing_ = false;
  grid_.stop_editing();
  show_active();
}

void Spreadsheet::on_new(void* self, Control&) { static_cast<Spreadsheet*>(self)->new_document(); }
void Spreadsheet::on_open(void* self, Control&) { static_cast<Spreadsheet*>(self)->ask_open(); }
void Spreadsheet::on_save(void* self, Control&) { static_cast<Spreadsheet*>(self)->save_file(); }
void Spreadsheet::on_save_as(void* self, Control&) { static_cast<Spreadsheet*>(self)->ask_save_as(); }
void Spreadsheet::on_close(void* self, Control&) { static_cast<Spreadsheet*>(self)->exit_requested(); }
void Spreadsheet::on_cut(void* self, Control&) { static_cast<Spreadsheet*>(self)->cut_selection(); }
void Spreadsheet::on_copy(void* self, Control&) { static_cast<Spreadsheet*>(self)->copy_selection(); }
void Spreadsheet::on_paste(void* self, Control&) { static_cast<Spreadsheet*>(self)->paste(); }
void Spreadsheet::on_delete(void* self, Control&) { static_cast<Spreadsheet*>(self)->clear_selection(); }
void Spreadsheet::on_select_all(void* self, Control&) { static_cast<Spreadsheet*>(self)->grid_.select_all(); }

// --- Clipboard ------------------------------------------------------------------------------------------------------------------------------------------

void Spreadsheet::copy_selection() {
  if (editing_) {   // text being typed: the formula bar's own copy
    formula_.copy_selection();
    return;
  }
  kernel::Clipboard* clip = clipboard();
  if (!clip) return;
  if (grid_.single_cell_selected() && sheet().text(grid_.active_column(), grid_.active_row()).empty()) {
    say("The cell is empty, so nothing was copied.");
    return;
  }
  // Whole columns and rows are copied as far as the sheet is used.
  const uint32_t left = grid_.selection_left(), top = grid_.selection_top();
  uint32_t right = grid_.selection_right(), bottom = grid_.selection_bottom(), columns, rows;
  sheet().used_extent(&columns, &rows);
  if (right + 1 >= view_.column_count()) right = columns > left ? columns - 1 : left;
  if (bottom + 1 >= view_.row_count()) bottom = rows > top ? rows - 1 : top;
  // On the clipboard goes the text of the cells (a date the way it shows); the cells themselves, with their formats, are kept for pasting them here.
  String text(allocator()), shown(allocator());
  copied_.clear();
  copy_sequence_ = 0;
  bool ok = true;
  for (uint32_t r = top; r <= bottom && ok; ++r) {
    for (uint32_t c = left; c <= right && ok; ++c) {
      if (c > left) ok = text.push_back('\t');
      StringView cell = sheet().text(c, r);
      const uint16_t format = sheet().format(c, r);
      if (cell.empty() && format == 0) continue;
      CopiedCell kept(allocator());
      // Of an array formula, the copied part goes along as one of its own, in the first cell of that part. Elsewhere its cells are their values.
      spreadsheet::CellRange array;
      const bool in_array = sheet().array_at(c, r, &array);
      if (in_array) {
        const uint32_t c0 = array.c0 > left ? array.c0 : left, r0 = array.r0 > top ? array.r0 : top;
        kept.part = c != c0 || r != r0;
        kept.columns = (array.c1 < right ? array.c1 : right) - c0 + 1;
        kept.rows = (array.r1 < bottom ? array.r1 : bottom) - r0 + 1;
      }
      kept.column = c - left;
      kept.row = r - top;
      kept.format = format;
      ok = ok && kept.text.assign(kept.part ? StringView() : cell) && copied_.push_back(util::move(kept));
      if (in_array || (book_ && !sheet().is_formula(c, r) && spreadsheet::is_date_kind(spreadsheet::format_kind(book_->format(format))))) {
        ok = ok && sheet().display(c, r, &shown);
        cell = shown.view();
      }
      for (const char ch : cell) ok = ok && text.push_back(ch == '\t' || ch == '\n' || ch == '\r' ? ' ' : ch);
    }
    ok = ok && text.push_back('\n');
  }
  if (!ok) [[unlikely]] {
    copied_.clear();
    say("There is not enough memory to copy that many cells.");
    return;
  }
  if (clip->set_text(text.view())) {
    copy_column_ = left;
    copy_row_ = top;
    copy_columns_ = right - left + 1;
    copy_rows_ = bottom - top + 1;
    copy_sequence_ = clip->sequence();
    say("Copied.");
  }
}

void Spreadsheet::cut_selection() {
  if (editing_) {
    formula_.cut_selection();
    return;
  }
  if (refuse_part(selection())) return;
  copy_selection();
  clear_selection();
}

void Spreadsheet::clear_selection() {
  if (editing_) {
    cancel_edit();
    return;
  }
  if (refuse_part(selection())) return;
  begin_change();
  clear_cells(grid_.selection_left(), grid_.selection_top(), grid_.selection_right(), grid_.selection_bottom());
  end_change();
}

// Calls f(column, row, text) for the cells of text with tabs between columns and line breaks between rows, the first at (column, row).
template <class Function>
void Spreadsheet::pasted_cells(StringView text, uint32_t column, uint32_t row, Function&& f) {
  String cell(allocator());
  uint32_t c = column;
  auto put_next = [&] {
    if (c < spreadsheet::kColumns && row < spreadsheet::kRows) f(c, row, cell.view());
    cell.clear();
  };
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (ch == '\t') {
      put_next();
      ++c;
    } else if (ch == '\n' || ch == '\r') {
      if (ch == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
      put_next();
      c = column;
      ++row;
    } else if (!cell.push_back(ch)) [[unlikely]] {
      return;
    }
  }
  if (!cell.empty()) put_next();
}

void Spreadsheet::paste() {
  if (editing_) {
    formula_.paste();
    return;
  }
  kernel::Clipboard* clip = clipboard();
  String text(allocator());
  if (!clip || !clip->get_text(&text) || text.empty()) return;   // (the menu item is disabled then)
  const bool ours = copy_sequence_ != 0 && clip->sequence() == copy_sequence_;   // still the cells copied here: formulas move along
  const int32_t dc = static_cast<int32_t>(grid_.active_column()) - static_cast<int32_t>(copy_column_);
  const int32_t dr = static_cast<int32_t>(grid_.active_row()) - static_cast<int32_t>(copy_row_);
  const uint32_t column = grid_.active_column(), row = grid_.active_row();
  uint32_t max_column = column, last_row = row;
  String shifted(allocator());
  bool any = false;
  if (ours) {   // the cells themselves, with their formats
    const uint32_t c1 = copy_columns_ < spreadsheet::kColumns - column ? column + copy_columns_ - 1 : spreadsheet::kColumns - 1;
    const uint32_t r1 = copy_rows_ < spreadsheet::kRows - row ? row + copy_rows_ - 1 : spreadsheet::kRows - 1;
    if (refuse_part({column, row, c1, r1})) return;
    begin_change();
    clear_cells(column, row, c1, r1);
    for (const CopiedCell& kept : copied_.view()) {
      if (kept.column > c1 - column || kept.row > r1 - row) continue;
      const uint32_t to_column = column + kept.column, to_row = row + kept.row;
      if (kept.part) {
        if (kept.format != 0) put_format(to_column, to_row, kept.format);
        continue;
      }
      StringView value = kept.text.view();
      if ((value.starts_with('=') || value.starts_with("{=")) && value.size() > 1 && spreadsheet::Sheet::shift_references(value, dc, dr, &shifted)) value = shifted.view();
      if (kept.columns == 1 && kept.rows == 1) {
        put(to_column, to_row, value, kept.format);
        continue;
      }
      put_format(to_column, to_row, kept.format);
      put_array({to_column, to_row, kept.columns - 1 < c1 - to_column ? to_column + kept.columns - 1 : c1, kept.rows - 1 < r1 - to_row ? to_row + kept.rows - 1 : r1}, value);
    }
    max_column = c1;
    last_row = r1;
    any = true;
  } else {   // text: first where it goes, then the cells
    pasted_cells(text.view(), column, row, [&](uint32_t c, uint32_t r, StringView) {
      max_column = c > max_column ? c : max_column;
      last_row = r;
      any = true;
    });
    if (any && refuse_part({column, row, max_column, last_row})) return;
    begin_change();
    pasted_cells(text.view(), column, row, [&](uint32_t c, uint32_t r, StringView value) { put(c, r, value); });
  }
  end_change();
  if (any) {
    grid_.select(grid_.active_column(), grid_.active_row(), false);
    grid_.select(max_column, last_row, true);
  }
  say("Pasted.");
}

// --- Files ----------------------------------------------------------------------------------------------------------------------------------------------

void Spreadsheet::carry_out(Next next, StringView path) {
  if (next == Next::New) start_new();
  else if (next == Next::Open) show_open_dialog();
  else if (next == Next::OpenFile) read_book(path);
}

void Spreadsheet::start_new() {
  UniquePointer<spreadsheet::Workbook> book = new_book(allocator());
  if (!book) [[unlikely]] {
    say("There is not enough memory for a new sheet.");
    return;
  }
  take_book(util::move(book));
  format_ = FileFormat::Xlsx;
  separator_ = 0;
  name_new_document();
  say("New sheet.");
}

bool Spreadsheet::new_document() {
  if (!finish_edit()) return false;
  if (!ready_for(Next::New)) return false;
  start_new();
  return true;
}

void Spreadsheet::ask_open() {
  if (!can_open() || !manager()) return;   // (the menu item is disabled then)
  if (finish_edit() && ready_for(Next::Open)) show_open_dialog();
}

void Spreadsheet::show_open_dialog() {
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, "", false, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kOpenFilters, sizeof(kOpenFilters) / sizeof(kOpenFilters[0]), start.view(), {&Spreadsheet::on_open_picked, this}))
    say("The Open dialog is already open for another window.");
}

void Spreadsheet::ask_save_as() {
  if (!can_open() || !manager()) {
    save_abandoned();
    return;
  }
  if (!finish_edit()) {
    save_abandoned();
    return;
  }
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, "", true, &start);
  // (a new workbook's name gets the extension of its format, which picks that kind in the dialog)
  if (path().empty() && (!start.push_back('.') || !start.append(spreadsheet::format_info(format_).extension))) [[unlikely]] start.clear();
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save As", kSaveFilters, sizeof(kSaveFilters) / sizeof(kSaveFilters[0]), start.view(), {&Spreadsheet::on_save_picked, this})) {
    save_abandoned();
    say("The Save As dialog is already open for another window.");
  }
}

void Spreadsheet::on_open_picked(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  if (s->dialog_->accepted()) s->read_book(s->dialog_->selected_path());   // (the unsaved changes were dealt with before the dialog opened)
}

void Spreadsheet::on_save_picked(void* self, Control&) {
  auto* s = static_cast<Spreadsheet*>(self);
  if (s->dialog_->accepted()) s->write_book(s->dialog_->selected_path());
  else s->save_abandoned();
}

bool Spreadsheet::open_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested, &path) || path.empty()) return false;
  if (!fs_) {
    say("There is no disk to open files from.");
    return false;
  }
  if (!finish_edit()) return false;
  if (!ready_for(Next::OpenFile, path.view())) return false;
  return read_book(path.view());
}

bool Spreadsheet::read_book(StringView path) {
  if (!fs_) return false;
  const StringView name = name_of(path);
  UniquePointer<IFile> file;
  Status status = fs_->open_file(path, OpenMode::Read, &file);
  if (status != Status::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  const uint64_t size = file->size();
  if (size > kMaxFileBytes) {
    notify(NoticeKind::Error, "\"%1\" is too large for Spreadsheet, which opens files of up to 64 MB. Open it with another program.", name);
    return false;
  }
  ArrayView<uint8_t> bytes = allocate_view<uint8_t>(allocator(), size ? size : 1);
  uint64_t got = 0;
  status = bytes.empty() ? Status::OutOfMemory : size ? file->read(0, bytes.first(size), &got) : Status::Ok;
  file.reset();
  if (status != Status::Ok) {
    release_view(allocator(), bytes);
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  // A file is what its content says it is; its name only decides between the formats that have no mark of their own (text with separators) and between a
  // workbook and a template. What is open now stays until the file has been read.
  const ConstByteView data = bytes.first(got);
  FileFormat format = FileFormat::Csv;
  (void)spreadsheet::format_for_name(path, &format);
  format = spreadsheet::detect_format(allocator(), data, format);
  spreadsheet::FileReport report;
  auto book = UniquePointer<spreadsheet::Workbook>::make(allocator(), allocator());
  const BookStatus read = book ? spreadsheet::read_workbook(data, format, book.get(), &report) : BookStatus::OutOfMemory;
  release_view(allocator(), bytes);
  if (read != BookStatus::Ok) {
    if (read == BookStatus::Protected) {
      notify(NoticeKind::Error, "\"%1\" is protected with a password, and Spreadsheet cannot open such files. Save it without a password in the program it comes from.", name);
    } else if (read == BookStatus::TooLarge) {
      notify(NoticeKind::Error, "\"%1\" holds more than Spreadsheet can open. Open it with another program.", name);
    } else if (read == BookStatus::InvalidData) {
      notify(NoticeKind::Error, "\"%1\" could not be opened: it is damaged, or not of the kind \"%2\".", name, spreadsheet::format_info(format).name);
    } else {
      notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(Status::OutOfMemory, false));
    }
    return false;
  }
  take_book(util::move(book));
  format_ = format;
  separator_ = report.separator;
  name_document(path);
  String message(allocator());
  format_message(&message, "Opened \"%1\".", document_name());
  say(message.view());
  if (report.dropped) {
    String count(allocator());
    count.append_uint(report.dropped);
    notify(NoticeKind::Warning, "\"%1\" is larger than a sheet can be: %2 cells were left out. Saving it under the same name would lose them.", document_name(), count.view());
  } else if (report.extras) {
    notify(NoticeKind::Warning, "\"%1\" has charts, pictures, comments or macros, which Spreadsheet does not show. Saving it under the same name would lose them.", document_name());
  }
  return true;
}

bool Spreadsheet::save_file(StringView requested) {
  if (!finish_edit()) {
    save_abandoned();
    return false;
  }
  String path(allocator());
  if (!normalize(requested.empty() ? this->path() : requested, &path) || path.empty()) {
    ask_save_as();   // nowhere to save to yet: the same as Save As
    return false;
  }
  if (path.view().equals(this->path()) && !spreadsheet::format_info(format_).writable) {
    say("Files of this kind can only be opened. Save it as another kind.");
    ask_save_as();
    return false;
  }
  return write_book(path.view());
}

bool Spreadsheet::write_book(StringView path) {
  if (!fs_) {
    save_abandoned();
    say("There is no disk to save files on.");
    return false;
  }
  // The name's extension says the format; a name without one this application knows keeps the workbook's, and so does text saved over itself.
  FileFormat format = format_;
  const bool same_file = path.equals(this->path());
  if (!same_file || !is_text(format_)) (void)spreadsheet::format_for_name(path, &format);
  const spreadsheet::FormatInfo& info = spreadsheet::format_info(format);
  if (!info.writable) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved: files of the kind \"%2\" can only be opened. Save it as another kind.", name_of(path), info.name);
    return false;
  }
  ByteBuffer content(allocator());
  spreadsheet::FileReport report;
  const BookStatus made = book_ ? spreadsheet::write_workbook(*book_, format, &content, &report, same_file ? separator_ : '\0') : BookStatus::OutOfMemory;
  if (made != BookStatus::Ok) {
    save_abandoned();
    if (made == BookStatus::TooLarge) notify(NoticeKind::Error, "\"%1\" could not be saved: the workbook is too large for the kind \"%2\".", name_of(path), info.name);
    else notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(Status::OutOfMemory, true));
    return false;
  }
  UniquePointer<IFile> file;
  Status status = fs_->open_file(path, OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == Status::Ok && content.size() != 0) status = file->write(0, content.view(), &written);
  if (status == Status::Ok) status = file->flush();
  file.reset();
  if (status != Status::Ok) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(status, true));
    return false;
  }
  fs_->flush();
  String saved(allocator());
  saved.assign(path);   // (`path` may be the frame's own path, which name_document() replaces)
  name_document(saved.view());
  format_ = format;
  if (!same_file) separator_ = 0;
  // A file that lacks some of the cells does not count as the workbook saved: it stays open, with its changes, until it is saved whole or given up.
  if (!info.many_sheets && sheet_count() > 1) {
    save_abandoned();
    String message(allocator());
    format_message(&message, "Only the sheet \"%1\" was saved: a file of the kind \"%2\" holds one sheet.", book_->sheet_name(active_sheet()), info.name);
    message.append(" To keep the other sheets too, save the workbook as an Excel Workbook.");
    notify(NoticeKind::Warning, message.view());
    return false;
  }
  if (report.dropped) {
    save_abandoned();
    String message(allocator()), count(allocator());
    count.append_uint(report.dropped);
    format_message(&message, "%1 cells could not be saved whole: files of the kind \"%2\" cannot hold them.", count.view(), info.name);
    message.append(" To keep them, save the workbook as an Excel Workbook.");
    notify(NoticeKind::Warning, message.view());
    return false;
  }
  if (book_) book_->mark_saved();
  widths_changed_ = false;
  String message(allocator());
  format_message(&message, info.keeps_formulas ? "Saved \"%1\"." : "Saved \"%1\". The file has the results of the formulas, not the formulas.", document_name());
  say(message.view());
  document_saved();   // (what waited for the save - New, Open, closing - goes ahead)
  return true;
}

// --- Keys -----------------------------------------------------------------------------------------------------------------------------------------------

bool Spreadsheet::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if (args.modifiers & hardware::modifier::kControl) {
    switch (args.usage) {
      case key::kA + 13: new_document(); return true;  // N
      case key::kA + 14: ask_open(); return true;      // O
      case key::kA + 18:                               // S
        if (args.modifiers & hardware::modifier::kShift) ask_save_as();
        else if (can_save()) save_file();
        return true;
      case key::kPageUp: on_previous_sheet(this, *this); return true;
      case key::kPageDown: on_next_sheet(this, *this); return true;
      case key::kA + 25:                               // Z (with Shift: the same as Y); while a cell is typed in the keys are the text box's
        if (editing_) break;
        if (args.modifiers & hardware::modifier::kShift) redo();
        else undo();
        return true;
      case key::kA + 24:                               // Y
        if (editing_) break;
        redo();
        return true;
      case key::kEnter:
      case key::kKeypadEnter:                          // Ctrl+Shift+Enter: an array formula
        if (!(args.modifiers & hardware::modifier::kShift)) break;
        (void)enter_array();
        return true;
      default: break;
    }
  }
  // Keys of the formula bar that the text box passes up: they end the edit.
  Window* w = window();
  if (w && w->focus() == &formula_) {
    if (args.usage == key::kEnter || args.usage == key::kTab) {
      const uint32_t column = editing_ ? edit_column_ : grid_.active_column(), row = editing_ ? edit_row_ : grid_.active_row();
      const bool shift = args.modifiers & hardware::modifier::kShift;
      if (!finish_edit()) return true;
      w->set_focus(&grid_);
      if (args.usage == key::kEnter) grid_.select(column, shift && row > 0 ? row - 1 : row + 1);
      else grid_.select(shift && column > 0 ? column - 1 : column + 1, row);
      return true;
    }
    if (args.usage == key::kEscape) {
      cancel_edit();
      w->set_focus(&grid_);
      return true;
    }
  }
  return Frame::on_key(args);
}

}  // namespace desktop
