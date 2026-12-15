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

// The spreadsheet application: a window with a menu bar (File: New, Open, Save, Save As, Exit; Edit: Undo, Redo, Cut, Copy, Paste, Delete, Select All;
// Help: About Spreadsheet), a formula bar
// (the active cell's address and the text of the cell, which is where cells are edited), the grid of cells and a status bar with the sums of the selected
// numbers. Typing in the grid starts an edit in the formula bar (the text shows in the cell as well); Enter keeps it and moves down, Tab keeps it and moves
// right, Escape drops it; so does nothing but clicking another cell keep it. Cells hold numbers, text and formulas (see spreadsheet::Sheet). Workbooks are
// opened and saved in the formats of spreadsheet::FileFormat (docs/Spreadsheet.md). One with several sheets has a list of them beside the formula bar, and
// Ctrl+Page Up and Ctrl+Page Down go from sheet to sheet. Ctrl+N, Ctrl+O, Ctrl+S and Ctrl+Shift+S do what the menu items do. The title is "Sheet name - Spreadsheet" (a new one is
// "Sheet 1", "Sheet 2"...), and New, Open and closing the window ask Save / Don't Save / Cancel first when there are unsaved changes (see DocumentFrame).
// Copy puts the selected cells on the clipboard as tab separated text; pasting that into the sheet again moves the cell references of copied formulas along.
// Every change to the cells (an entry, Delete, Cut, Paste) can be taken back with Undo (Ctrl+Z) and made again with Redo (Ctrl+Y): the cells as they were are
// remembered before each one, up to kMaxUndoSteps of them within kMaxUndoBytes. A right click on a cell (Shift+F10, the Menu key) opens the cells' menu.
// Ctrl+Shift+Enter (Edit > Enter Array Formula) keeps a formula as an array formula that fills the selected cells. Such cells change together only: typing
// into one of them, and deleting, cutting or pasting over some of them, is refused with a message. Edit > Select Array selects them all.
#pragma once
#include "Desktop/DocumentFrame.hpp"
#include "Desktop/FileDialog.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/SpreadsheetGrid.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "ObjectContainer/List.hpp"
#include "Spreadsheet/Formats.hpp"
#include "Utility/UniquePointer.hpp"

namespace desktop {

class Spreadsheet : public DocumentFrame {
 public:
  static constexpr uint64_t kMaxFileBytes = 64u << 20;
  static constexpr uint32_t kMaxUndoSteps = 32;
  static constexpr uint64_t kMaxUndoBytes = 4u << 20;

  explicit Spreadsheet(allocators::IAllocator& allocator);

  // Does the file name say it is a spreadsheet? (Not for web pages, XML and plain text, which have programs of their own.)
  static bool is_sheet_name(StringView name);

  // The filesystem files are opened from and saved to (nullptr: none). It must outlive the window.
  void set_file_system(filesystem::IFileSystem* fs) { fs_ = fs; }
  // The dialog that Open and Save As use (nullptr: none, the commands are then disabled). It must outlive the window.
  void set_file_dialog(FileDialog* dialog) { dialog_ = dialog; }

  // Starts an empty, unnamed workbook. False (and nothing changes yet) while there are unsaved changes: the question about them is then on the screen
  // and the new sheet starts when the answer allows it.
  bool new_document();
  // Loads the file at `path`, whatever its format. False if it cannot be read (an error dialog says why) or unsaved changes are in the way.
  bool open_file(StringView path);
  // Writes the workbook to `path` (the file it came from when empty; with neither, the Save As dialog opens and this returns false). The name's extension
  // says the format.
  bool save_file(StringView path = StringView());
  void ask_open();
  void ask_save_as();

  // The sheet that is shown, and the workbook it is in.
  spreadsheet::Sheet& sheet();
  uint32_t sheet_count() const { return book_ ? book_->sheet_count() : 0; }
  uint32_t active_sheet() const { return book_ ? book_->active() : 0; }
  void show_sheet(uint32_t index);
  gui::DropDown& sheet_list() { return sheets_; }
  spreadsheet::FileFormat format() const { return format_; }
  bool modified() const { return (book_ && book_->modified()) || widths_changed_; }
  gui::SpreadsheetGrid& grid() { return grid_; }
  gui::TextBox& formula_bar() { return formula_; }
  gui::Label& name_label() { return name_box_; }
  gui::Label& status_label() { return status_; }
  gui::Label& summary_label() { return summary_; }
  gui::MenuBar& menu_bar() { return menu_; }
  // The menu of the cells: Cut, Copy, Paste, Delete, Select All.
  gui::ContextMenu& cell_menu() { return cell_menu_; }
  // True while text is being typed into a cell and not yet kept.
  bool editing() const { return editing_; }

  // A file dragged here from a file explorer is opened (just like File > Open).
  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return fs_ && !text.empty() && text[0] == '/'; }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override { open_file(text); }
  bool on_key(const gui::KeyArgs& args) override;

  // The edits as commands (what the menu does).
  void copy_selection();
  void cut_selection();
  void paste();
  void clear_selection();
  // Keeps the text being typed in the active cell. Returns false when nothing was being edited, or the cell cannot be changed by itself (a message says so and
  // the edit stays open).
  bool commit_edit();
  // Enters the formula being typed (or the active cell's) as an array formula into the selected cells; into those it fills already when the active cell is one
  // of them and no others are selected. False if that cannot be done (a message says why).
  bool enter_array();
  // Selects the cells of the array formula that the active cell belongs to.
  void select_array();
  // Drops the text being typed.
  void cancel_edit();
  // Takes back the last change to the cells / makes it again. False when there is none.
  bool undo();
  bool redo();
  bool can_undo() const { return undo_.count() > 0; }
  bool can_redo() const { return redo_.count() > 0; }

 protected:
  bool document_modified() const override { return modified(); }
  bool save_document() override { return save_file(); }
  void carry_out(Next next, StringView path) override;
  void say(StringView text) override { status_.set_text(text); }

 private:
  class View final : public gui::ISheetView {
   public:
    explicit View(Spreadsheet& owner) : owner_(owner) {}
    uint32_t column_count() const override { return columns_; }
    uint32_t row_count() const override { return rows_; }
    bool cell_text(uint32_t column, uint32_t row, String* out, bool* right) override { return owner_.sheet().display(column, row, out, right); }
    // The part of the sheet that can be reached: some way past the cells in use (the whole of it would leave the scroll bars nothing to show).
    void measure();

   private:
    Spreadsheet& owner_;
    uint32_t columns_ = 52, rows_ = 1000;
  };

  // The grid, with the one thing a context menu needs: a right click on a cell outside the selection selects that cell first.
  class Cells final : public gui::SpreadsheetGrid {
   public:
    using gui::SpreadsheetGrid::SpreadsheetGrid;
    void prepare_context_menu(int32_t x, int32_t y) override {
      uint32_t column, row;
      if (!cell_at(x, y, &column, &row)) return;
      if (column < selection_left() || column > selection_right() || row < selection_top() || row > selection_bottom()) select(column, row);
    }
  };
  // One cell as it was before a change, and all that one command changed (a cell may be in it more than once: the first time counts).
  struct OldCell {
    explicit OldCell(allocators::IAllocator& allocator) : text(allocator) {}
    uint32_t column = 0, row = 0;
    uint16_t format = 0;
    bool part = false;             // one of the other cells that an array formula fills, which begins in...
    spreadsheet::CellRange array;  // ... the cell that has these cells (if they are several) and the formula
    String text;
  };
  struct Step {
    explicit Step(allocators::IAllocator& allocator) : cells(allocator) {}
    List<OldCell> cells;
    uint32_t sheet = 0, column = 0, row = 0;   // what was shown, and the active cell
    int32_t resized = -1;                      // the column whose width changed
    uint32_t width = 0;
    uint64_t bytes = 0;
  };
  using History = List<UniquePointer<Step>>;
  // A cell that was copied, by its place in the copied block.
  struct CopiedCell {
    explicit CopiedCell(allocators::IAllocator& allocator) : text(allocator) {}
    uint32_t column = 0, row = 0;
    uint16_t format = 0;
    bool part = false;                   // of an array formula, which another of the copied cells has
    uint32_t columns = 1, rows = 1;      // that the array formula in this one fills
    String text;
  };

  static void on_undo(void* self, gui::Control&);
  static void on_redo(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);
  static void on_menu_opening(void* self, gui::Control&);
  static void on_previous_sheet(void* self, gui::Control&);
  static void on_next_sheet(void* self, gui::Control&);
  static void on_sheet_picked(void* self, gui::Control&);
  static void on_column_resized(void* self, gui::Control&);
  static void on_enter_array(void* self, gui::Control&);
  static void on_select_array(void* self, gui::Control&);
  bool begin_step(History* history);
  bool record(History* history, uint32_t column, uint32_t row);
  void end_step(History* history);
  void begin_change();
  void remember(uint32_t column, uint32_t row);
  // Changes a cell inside begin_change() and end_change(). If it is one of several with an array formula, they are all emptied first.
  void put(uint32_t column, uint32_t row, StringView text);
  void put(uint32_t column, uint32_t row, StringView text, uint16_t format);
  void put_format(uint32_t column, uint32_t row, uint16_t format);
  void put_array(const spreadsheet::CellRange& range, StringView text);
  void clear_cells(uint32_t c0, uint32_t r0, uint32_t c1, uint32_t r1);
  void end_change();
  bool swap_with(History* from, History* to);
  void forget_history();
  // What is edited for a cell: its text, for a date the date and not its number; and keeps what was typed.
  void text_to_edit(uint32_t column, uint32_t row, String* out);
  // False if the cell cannot be changed by itself.
  [[nodiscard]] bool enter(uint32_t column, uint32_t row, StringView typed);
  // Ends an edit, if there is one, before something else is done. False if what was typed cannot be kept: the edit then stays open.
  [[nodiscard]] bool finish_edit() { return !editing_ || commit_edit(); }
  spreadsheet::CellRange selection() const { return {grid_.selection_left(), grid_.selection_top(), grid_.selection_right(), grid_.selection_bottom()}; }
  // Says that these cells cannot be changed because they are only a part of an array formula's, if so.
  bool refuse_part(const spreadsheet::CellRange& range);
  template <class Function>
  void for_selected_cells(Function&& function);
  template <class Function>
  void pasted_cells(StringView text, uint32_t column, uint32_t row, Function&& function);
  // Another workbook takes the place of this one / another sheet is shown.
  void take_book(UniquePointer<spreadsheet::Workbook> book);
  void fill_sheet_list();
  void sheet_shown();
  void start_new();
  void show_open_dialog();
  void update_menus();
  bool can_open() const { return dialog_ && fs_; }
  bool can_save() const { return fs_ && (!path().empty() || dialog_); }
  static void on_new(void* self, gui::Control&);
  static void on_open(void* self, gui::Control&);
  static void on_save(void* self, gui::Control&);
  static void on_save_as(void* self, gui::Control&);
  static void on_close(void* self, gui::Control&);
  static void on_cut(void* self, gui::Control&);
  static void on_copy(void* self, gui::Control&);
  static void on_paste(void* self, gui::Control&);
  static void on_delete(void* self, gui::Control&);
  static void on_select_all(void* self, gui::Control&);
  static void on_open_picked(void* self, gui::Control&);
  static void on_save_picked(void* self, gui::Control&);
  static void on_selection(void* self, gui::Control&);
  static void on_edit_requested(void* self, gui::Control&);
  static void on_formula_changed(void* self, gui::Control&);
  void begin_edit(char first);
  bool read_book(StringView path);
  bool write_book(StringView path);
  void changed();                 // the sheet's cells changed: redraw, title, summary
  void show_active();             // the address and the text of the active cell
  void update_summary();

  UniquePointer<spreadsheet::Workbook> book_;
  spreadsheet::Sheet none_;       // stands in when there was no memory for a workbook
  spreadsheet::FileFormat format_ = spreadsheet::FileFormat::Xlsx;   // of the document's file
  char separator_ = 0;            // of the text file it came from
  bool widths_changed_ = false;   // (the sheets only know about their cells)
  View view_;
  gui::MenuBar menu_;
  gui::Panel formula_panel_, status_bar_;
  gui::Label name_box_, status_, summary_;
  gui::TextBox formula_;
  gui::DropDown sheets_;
  Cells grid_;
  gui::ContextMenu cell_menu_;
  gui::MenuItem *open_item_ = nullptr, *save_item_ = nullptr, *save_as_item_ = nullptr, *undo_item_ = nullptr, *redo_item_ = nullptr, *paste_item_ = nullptr, *ctx_paste_ = nullptr;
  gui::MenuItem *cut_item_ = nullptr, *delete_item_ = nullptr, *enter_array_item_ = nullptr, *select_array_item_ = nullptr, *ctx_cut_ = nullptr, *ctx_delete_ = nullptr, *ctx_select_array_ = nullptr;
  gui::MenuItem *previous_item_ = nullptr, *next_item_ = nullptr;
  History undo_, redo_;
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  bool editing_ = false, updating_ = false;
  uint32_t edit_column_ = 0, edit_row_ = 0;
  // The cells last copied: where they came from, and the clipboard's count then (to know that what is on it is still ours).
  uint32_t copy_column_ = 0, copy_row_ = 0;
  uint64_t copy_sequence_ = 0;
  uint32_t copy_columns_ = 0, copy_rows_ = 0;
  List<CopiedCell> copied_;
};

}  // namespace desktop
