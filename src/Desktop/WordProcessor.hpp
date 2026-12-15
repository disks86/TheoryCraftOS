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

// The word processor: documents with fonts, sizes, bold, italic, underline, strikethrough and colour, aligned, indented, bulleted and
// numbered paragraphs, line spacing and page breaks, shown as the pages they print on (gui::DocumentView) and checked for spelling and
// grammar as they are written. Documents open and save in every common word processor format (WordProcessor/Formats.hpp): Word
// (.docx, .docm, .dotx, .dotm), Word 97-2003 (.doc, .dot), OpenDocument (.odt, .ott, .fodt), Works (.wps), Rich Text (.rtf), web pages (.html), Markdown
// (.md) and plain text (.txt). A document is saved in the format it was opened in; a new one as a Word document. File > Export as PDF writes
// its pages as a PDF file (WordProcessor/PdfExport.hpp). See docs/WordProcessor.md.
//
// Every command is in the menus, with its shortcut; the format bar under the menus repeats the common ones and shows the state of the
// text at the caret. Edit > Find opens the find bar at the bottom (Escape closes it).
#pragma once
#include "Desktop/ColorDialog.hpp"
#include "Desktop/DocumentFrame.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/PrintDialog.hpp"
#include "Desktop/PrintService.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/DocumentView.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/ToolButton.hpp"

namespace desktop {

class WordProcessor : public DocumentFrame {
 public:
  static constexpr uint64_t kMaxFileBytes = 64ull * 1024 * 1024;   // (an RTF file is several times its text)
  static constexpr uint32_t kToolCount = 12;   // the buttons of the format bar: one for each gui::ToolGlyph
  static constexpr uint32_t kPrintZoom = 200;                      // pages are drawn for the printer at 192 dots to the inch
  static constexpr uint32_t kPreviewZoom = 50;

  explicit WordProcessor(allocators::IAllocator& allocator);
  ~WordProcessor();

  void set_file_system(filesystem::IFileSystem* fs) {
    fs_ = fs;
    view_.set_file_system(fs);
  }
  void set_file_dialog(FileDialog* dialog) { dialog_ = dialog; }
  void set_print_dialog(PrintDialog* dialog) { print_dialog_ = dialog; }
  void set_color_dialog(ColorDialog* dialog) { color_dialog_ = dialog; }
  void set_clock(const uint64_t* now_us) { view_.set_clock(now_us); }

  // True for the names of the files this application is the one to open: Word, Word 97-2003, OpenDocument, Works and Rich Text documents and
  // templates. (Web pages, Markdown and plain text open here from File > Open; the desktop gives them to the browser and the editor.)
  static bool is_document_name(StringView path);

  bool new_document();
  bool open_file(StringView path);
  // The format the document is saved in when its name says no other (WordProcessor/Formats.hpp).
  wordprocessor::FileFormat format() const { return format_; }
  bool save_file(StringView path = StringView());
  void ask_open();
  void ask_save_as();
  // File > Export as PDF: the Save dialog for a PDF file, then the document written as PDF there. The document's own file, name, format and
  // modified state stay as they are.
  void ask_export_pdf();
  bool export_pdf(StringView path);
  void ask_print();
  void show_find(bool replace);
  void hide_find();
  bool find_next(bool forward);
  void replace_one();
  void replace_everything();
  void set_zoom(uint32_t percent);

  gui::DocumentView& view() { return view_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::Label& status_label() { return status_; }
  gui::Label& page_label() { return page_; }
  gui::Label& words_label() { return words_; }
  gui::Label& zoom_label() { return zoom_; }
  gui::DropDown& font_box() { return font_; }
  gui::DropDown& size_box() { return size_; }
  gui::ToolButton& tool(gui::ToolGlyph icon) { return *tools_[static_cast<uint32_t>(icon)]; }
  gui::Panel& find_bar() { return find_bar_; }
  gui::TextBox& find_box() { return find_box_; }
  gui::TextBox& replace_box() { return replace_box_; }
  gui::CheckBox& match_case_box() { return match_case_; }
  gui::Button& find_next_button() { return find_next_; }
  gui::Button& replace_button() { return replace_; }
  gui::Button& replace_all_button() { return replace_all_; }

  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return fs_ && !text.empty() && text[0] == '/'; }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override { open_file(text); }
  bool on_key(const gui::KeyArgs& args) override;
  // The keyboard starts in the document, not in the format bar's first box.
  gui::Control* initial_focus() override { return &view_; }

 protected:
  bool document_modified() const override { return view_.modified(); }
  bool save_document() override { return save_file(); }
  void carry_out(Next next, StringView path) override;
  void say(StringView text) override { status_.set_text(text); }

 private:
  static constexpr uint64_t kCountedBytes = 256 * 1024;   // a longer document's words are counted when asked (Tools > Word Count), not as it is typed

  // The pages of the document as pictures, for the print service.
  class Pages final : public IPrintPages {
   public:
    explicit Pages(WordProcessor& owner) : owner_(owner) {}
    ~Pages();
    uint32_t page_count() override;
    graphics::Surface page(uint32_t index) override;

   private:
    WordProcessor& owner_;
    ArrayView<uint32_t> pixels_;
  };

  template <void (WordProcessor::*Method)()>
  static void call(void* self, gui::Control&) { (static_cast<WordProcessor*>(self)->*Method)(); }
  template <gui::ToolGlyph Icon>
  static void on_tool(void* self, gui::Control&) { static_cast<WordProcessor*>(self)->tool_clicked(Icon); }
  static void on_print_picked(void* self, gui::Control&);
  static void on_open_picked(void* self, gui::Control&);
  static void on_save_picked(void* self, gui::Control&);
  static void on_export_picked(void* self, gui::Control&);
  static void on_color_picked(void* self, gui::Control&);

  void start_new();
  void show_open_dialog();
  bool read_document(StringView path);
  bool write_document(StringView path);
  void tool_clicked(gui::ToolGlyph icon);
  void toggle_flag(uint8_t flag);
  void align(wordprocessor::Alignment alignment);
  void toggle_list(wordprocessor::ListKind kind);
  void set_line_spacing(uint16_t percent);
  void toggle_space_after();
  void font_picked();
  void size_picked();
  void ask_color();
  void toggle_spelling();
  void toggle_grammar();
  void word_count();
  void about();
  void exit_now() { exit_requested(); }
  void save_now() { static_cast<void>(save_file()); }
  void new_now() { static_cast<void>(new_document()); }
  void find_forward() { static_cast<void>(find_next(true)); }
  void find_backward() { static_cast<void>(find_next(false)); }
  void show_find_only() { show_find(false); }
  void show_replace() { show_find(true); }
  void zoom_in();
  void zoom_out();
  void zoom_actual() { set_zoom(100); }
  void sans_font() { set_family(wordprocessor::FontFamily::Sans); }
  void serif_font() { set_family(wordprocessor::FontFamily::Serif); }
  void mono_font() { set_family(wordprocessor::FontFamily::Mono); }
  void larger_text() { change_size(2); }
  void smaller_text() { change_size(-2); }
  void set_family(wordprocessor::FontFamily family);
  void change_size(int32_t half_points);
  void tool_hint();
  void bold() { toggle_flag(wordprocessor::TextStyle::kBold); }
  void italic() { toggle_flag(wordprocessor::TextStyle::kItalic); }
  void underline() { toggle_flag(wordprocessor::TextStyle::kUnderline); }
  void strike() { toggle_flag(wordprocessor::TextStyle::kStrike); }
  void align_left() { align(wordprocessor::Alignment::Left); }
  void align_center() { align(wordprocessor::Alignment::Center); }
  void align_right() { align(wordprocessor::Alignment::Right); }
  void align_justify() { align(wordprocessor::Alignment::Justify); }
  void bullets() { toggle_list(wordprocessor::ListKind::Bullet); }
  void numbers() { toggle_list(wordprocessor::ListKind::Number); }
  void indent() { view_.change_indent(1); focus_view(); }
  void outdent() { view_.change_indent(-1); focus_view(); }
  void single_spacing() { set_line_spacing(100); }
  void wide_spacing() { set_line_spacing(150); }
  void double_spacing() { set_line_spacing(200); }
  void page_break() { view_.insert_page_break(); focus_view(); }
  void undo() { view_.undo(); }
  void redo() { view_.redo(); }
  void cut() { view_.cut_selection(); }
  void copy() { view_.copy_selection(); }
  void paste() { view_.paste(); }
  void erase() { view_.delete_selection(); }
  void select_all() { view_.select_all(); }
  void edited();          // the document changed
  void moved();           // the caret, the selection or the zoom changed
  void failed();          // a change could not be made
  void find_text_changed();
  void update_menus();
  void update_format_bar();
  void update_status();
  void update_find_buttons();
  void focus_view();
  bool can_open() const { return dialog_ && fs_; }
  bool can_save() const { return fs_ && (!path().empty() || dialog_); }
  bool can_print() const { return print_dialog_ != nullptr; }
  void release_preview();

  gui::MenuBar menu_;
  gui::Panel format_bar_;
  gui::DropDown font_, size_;
  gui::Label gap1_, gap2_, gap3_, gap4_;   // the space between the groups of the format bar
  gui::ToolButton bold_, italic_, underline_, strike_, left_, center_, right_, justify_, bullets_, numbers_, outdent_, indent_;
  gui::ToolButton* tools_[kToolCount];
  gui::Panel status_bar_;
  gui::Label status_, page_, words_, zoom_;
  gui::Panel find_bar_;
  gui::Label find_label_, replace_label_;
  gui::TextBox find_box_, replace_box_;
  gui::Button find_next_, replace_, replace_all_, find_close_;
  gui::CheckBox match_case_;
  font::FontSet fonts_;                  // the fonts the document is set in (the system's bundled ones, read when text is first shown)
  gui::DocumentView view_;
  gui::MenuItem *open_item_ = nullptr, *save_item_ = nullptr, *save_as_item_ = nullptr, *export_item_ = nullptr, *print_item_ = nullptr;
  gui::MenuItem *undo_item_ = nullptr, *redo_item_ = nullptr, *cut_item_ = nullptr, *copy_item_ = nullptr, *paste_item_ = nullptr, *delete_item_ = nullptr;
  gui::MenuItem *find_next_item_ = nullptr, *find_previous_item_ = nullptr;
  gui::MenuItem *bold_item_ = nullptr, *italic_item_ = nullptr, *underline_item_ = nullptr, *strike_item_ = nullptr, *color_item_ = nullptr;
  gui::MenuItem *left_item_ = nullptr, *center_item_ = nullptr, *right_item_ = nullptr, *justify_item_ = nullptr, *bullets_item_ = nullptr, *numbers_item_ = nullptr;
  gui::MenuItem *outdent_item_ = nullptr, *single_item_ = nullptr, *wide_item_ = nullptr, *double_item_ = nullptr, *space_after_item_ = nullptr;
  gui::MenuItem *spelling_item_ = nullptr, *grammar_item_ = nullptr, *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr;
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  wordprocessor::FileFormat format_ = wordprocessor::FileFormat::Docx;   // what the document was opened as, and is saved as
  PrintDialog* print_dialog_ = nullptr;
  ColorDialog* color_dialog_ = nullptr;
  gui::MenuItem* sans_item_ = nullptr;
  gui::MenuItem* serif_item_ = nullptr;
  gui::MenuItem* mono_item_ = nullptr;
  gui::MenuItem* larger_item_ = nullptr;
  gui::MenuItem* smaller_item_ = nullptr;
  bool welcome_ = false;                 // the status bar still has the line a new window starts with
  bool hinting_ = false;                 // the status bar shows what a button of the format bar does
  bool syncing_ = false;                 // the format bar is being set from the document: its boxes' changes are not commands
  ArrayView<uint32_t> preview_pixels_;   // the first page, small, for the Print dialog's preview
  graphics::Surface preview_;
};

}  // namespace desktop
