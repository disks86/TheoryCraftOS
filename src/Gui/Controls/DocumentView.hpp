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

// The page view of a word processor: a document (WordProcessor/Document.hpp) shown as its pages, one under the other, and edited in
// place. Text is drawn in the system's fonts; what is on screen is what is printed (render_page draws the same pages into a picture).
//
// Keyboard: the arrows move the caret (with Ctrl by words and paragraphs), Home and End go to the ends of the line (with Ctrl of the
// document), Page Up and Page Down move by a screenful; Shift extends the selection with any of them. Typing replaces the selection.
// Enter starts a paragraph, Shift+Enter a line within the paragraph, Ctrl+Enter a page. Backspace and Delete erase (with Ctrl a word).
// Tab at the start of a list item or an indented paragraph indents it, Shift+Tab takes the indent back. Ctrl+A selects everything,
// Ctrl+X/C/V (and Shift+Delete, Ctrl+Insert, Shift+Insert) cut, copy and paste, Ctrl+Z undoes, Ctrl+Y or Ctrl+Shift+Z redoes, Ctrl+B,
// Ctrl+I and Ctrl+U set bold, italic and underline. The Menu key opens the context menu at the caret.
// Mouse: a click places the caret, a drag selects, a double click selects a word, a third click the paragraph; the wheel scrolls; a
// right click opens the context menu.
//
// Spelling and grammar (Proofing/ProofingService.hpp) are checked as the document changes: a misspelled word is underlined in the
// theme's error colour, a grammar or punctuation mistake in its information colour. The context menu on an underlined place offers the
// corrections, and for a word "Add to Dictionary" and "Ignore All". A copy keeps its formatting when it is pasted back into a document
// view; other programs get the plain text.
#pragma once
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Control.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Proofing/ProofingTypes.hpp"
#include "Proofing/UserDictionary.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"
#include "WordProcessor/Formats.hpp"
#include "WordProcessor/PagePainter.hpp"

namespace gui {

class DocumentView : public Control {
 public:
  using Position = wordprocessor::Position;
  using Range = wordprocessor::Range;
  using Status = wordprocessor::Status;
  using TextStyle = wordprocessor::TextStyle;
  using ParagraphStyle = wordprocessor::ParagraphStyle;

  static constexpr int32_t kBorder = 2, kPageGap = 12;
  static constexpr uint64_t kDoubleClickUs = 500000;
  static constexpr uint32_t kMaxSuggestions = 5;
  static constexpr uint32_t kMaxProofedBytes = 64 * 1024;   // a longer paragraph is not checked
  static constexpr uint32_t kPaper = 0xFFFFFFFF, kInk = 0xFF000000;   // the sheet and the caret on it: a document's own colours, not the theme's

  DocumentView(allocators::IAllocator& allocator, font::FontSet& fonts);

  // --- The document
  const wordprocessor::Document& document() const { return document_; }
  // An empty document; a file's content read as `format` (WordProcessor/Formats.hpp). On failure the document is empty.
  [[nodiscard]] Status new_document();
  [[nodiscard]] Status load(ConstByteView data, wordprocessor::FileFormat format);
  // A document that the program makes: `fill` adds to an empty one (Document::append_text ...) and returns false if memory ran out. It counts
  // as saved. On failure the document is empty.
  [[nodiscard]] Status load(bool (*fill)(void* context, wordprocessor::Document* document), void* context);
  // The document written as `format` into `*out` (emptied first).
  [[nodiscard]] Status save(wordprocessor::FileFormat format, ByteBuffer* out) const;
  bool modified() const { return document_.modified(); }
  void mark_saved();
  // What the last change that could not be made failed with (the handler given to on_failed is fired then).
  Status last_failure() const { return last_failure_; }

  // --- The caret and the selection
  Position caret() const { return caret_; }
  Range selection() const { return document_.ordered(Range{anchor_, caret_}); }
  bool has_selection() const { return !(anchor_ == caret_); }
  void select(Range range);
  void select_all();
  uint32_t page_count() const { return layout_.page_count(); }
  uint32_t caret_page() const;

  // --- Editing
  bool insert_text(StringView text);
  void delete_selection();
  bool copy_selection();
  bool cut_selection();
  void paste();
  bool can_paste() const;
  bool can_undo() const { return document_.can_undo(); }
  bool can_redo() const { return document_.can_redo(); }
  void undo();
  void redo();
  void insert_page_break();

  // --- Formatting. With a selection the selected text changes; without one, what is typed next.
  // The style at the caret or of the selection; `*same` gets the wordprocessor::text_mask bits that hold for all of it.
  TextStyle text_style(uint32_t* same = nullptr) const;
  void set_text_style(uint32_t mask, const TextStyle& style);
  void toggle(uint8_t flag);   // TextStyle::kBold ...: off if all of the selection has it, on otherwise
  // Of the paragraphs the selection touches.
  ParagraphStyle paragraph_style(uint32_t* same = nullptr) const;
  void set_paragraph_style(uint32_t mask, const ParagraphStyle& style);
  void change_indent(int32_t steps);

  // --- Finding. The search goes around the ends of the document.
  bool find(StringView needle, bool forward, bool match_case);
  // Replaces the selection if it is an occurrence of `needle`, then selects the next one. True if something was replaced.
  bool replace_selected(StringView needle, StringView with, bool match_case);
  uint32_t replace_all(StringView needle, StringView with, bool match_case);

  // --- Spelling and grammar
  void set_proofing(bool spelling, bool grammar);
  bool checks_spelling() const { return spelling_; }
  bool checks_grammar() const { return grammar_; }
  // Where "Add to Dictionary" saves the user's dictionary (nullptr: kept until the system restarts).
  void set_file_system(filesystem::IFileSystem* files) { UiGuard lock(this); files_ = files; }
  // How many places of the paragraph are underlined (for tests and the status bar).
  uint32_t issue_count(uint32_t paragraph);

  // --- The view
  uint32_t zoom() const { return layout_.zoom(); }
  void set_zoom(uint32_t percent);
  // The sheet is as large as the view (a note in a side pane) instead of a printer's page.
  void set_fit_sheet(bool fit) { UiGuard lock(this); fit_sheet_ = fit; invalidate(); }
  // The time (microseconds) double clicks are measured with; read on every click.
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }
  // Fired when the document changed / the caret or the selection moved / a change failed.
  void on_changed(Handler handler) { UiGuard lock(this); changed_ = handler; }
  void on_caret_moved(Handler handler) { UiGuard lock(this); moved_ = handler; }
  void on_failed(Handler handler) { UiGuard lock(this); failed_ = handler; }
  ScrollBar& vertical_scroll_bar() { return vscroll_; }
  Rect2D body_rect() const;
  // Where the caret is drawn, in the control's coordinates.
  Rect2D caret_rect() const;
  // The position under a point of the control.
  Position position_at(int32_t x, int32_t y) const;

  // --- Printing: the pages as they are set at `zoom_percent` (100 is 96 dots to the inch).
  struct PageSize {
    uint32_t width = 0, height = 0;
  };
  PageSize page_size(uint32_t zoom_percent) const;
  // Draws a page onto `renderer` at (0, 0), paper included. False if memory ran out or there is no such page.
  [[nodiscard]] bool render_page(graphics::IRenderer2D& renderer, uint32_t page, uint32_t zoom_percent);
  // The document as a PDF file into `*out` (WordProcessor/PdfExport.hpp): its pages on the sheet the view sets them on, titled `title`.
  // The document is not changed. On failure `*out` is empty.
  [[nodiscard]] Status export_pdf(StringView title, ByteBuffer* out);

  bool focusable() const override { return true; }
  bool shows_caret() const override { return focused() && enabled(); }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  void on_mouse_wheel_x(const MouseArgs& args) override { if (hscroll_.visible()) hscroll_.on_mouse_wheel_x(args); }
  bool scrolls_sideways() const override { return hscroll_.visible(); }
  bool on_key(const KeyArgs& args) override;
  void prepare_context_menu(int32_t x, int32_t y) override;
  CursorShape cursor_shape(int32_t x, int32_t y) const override { return contains(body_rect(), x, y) ? CursorShape::IBeam : CursorShape::Arrow; }
  ContextMenu& context_menu_for_test() { return context_; }
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {480, 320}; }

 private:
  struct Mark {
    uint32_t start = 0, end = 0;
    proofing::IssueKind kind = proofing::IssueKind::Spelling;
  };
  // What is wrong with one paragraph, kept under the paragraph's revision.
  struct Proof {
    explicit Proof(allocators::IAllocator& allocator) : marks(allocator) {}
    List<Mark> marks;
    uint32_t revision = 0;
  };
  static constexpr uint32_t kMaxProofs = 256;

  bool sync();                       // the layout follows the document
  void loaded();                     // another document stands in document_
  void after_change();               // the document changed: layout, scroll bars, caret in view, handlers
  void fail(Status status);
  bool edit(Range range, StringView text, wordprocessor::EditKind kind);
  void move_caret(Position position, bool extend, bool keep_column = false);
  void move_vertically(int32_t lines, bool extend);
  void move_by_page(int32_t direction, bool extend);
  Position position_in_document(int32_t x_in_page, int32_t y) const;   // (y in the document's own rows)
  void erase_backwards(bool word);
  void fit_sheet();                  // sizes the sheet for set_fit_sheet()
  void update_scroll_bars();
  void ensure_caret_visible();
  int32_t page_x() const;            // of a page's left edge, in the body
  int32_t page_top(uint32_t page) const;   // in the document's own rows (the scroll is not taken off)
  int32_t total_height() const;
  int32_t total_width() const;
  const Proof* proof_of(uint32_t paragraph);
  void forget_proofs() { proofs_.clear(); }
  bool mark_at(Position position, Mark* out);
  void build_context_menu();
  void apply_suggestion(uint32_t index);
  static void opening(void* self, Control&);
  static void scrolled(void* self, Control&);
  template <uint32_t N>
  static void run_suggestion(void* self, Control&) { static_cast<DocumentView*>(self)->apply_suggestion(N); }
  static void run_add_word(void* self, Control&);
  static void run_ignore(void* self, Control&);
  static void run_cut(void* self, Control&) { static_cast<DocumentView*>(self)->cut_selection(); }
  static void run_copy(void* self, Control&) { static_cast<DocumentView*>(self)->copy_selection(); }
  static void run_paste(void* self, Control&) { static_cast<DocumentView*>(self)->paste(); }
  static void run_select_all(void* self, Control&) { static_cast<DocumentView*>(self)->select_all(); }

  wordprocessor::Document document_;
  wordprocessor::FontMeasurer measurer_;
  wordprocessor::DocumentLayout layout_;
  wordprocessor::DocumentLayout print_layout_;   // the same document set for the printer's dots
  wordprocessor::PagePainter painter_;
  Position caret_, anchor_;
  int32_t wanted_x_ = -1;            // 26.6: where Up and Down aim for (-1: where the caret is)
  TextStyle pending_style_;          // what is typed next is in this style (set without a selection)
  bool has_pending_ = false;
  Status last_failure_ = Status::Ok;
  int32_t scroll_x_ = 0, scroll_y_ = 0;
  bool fit_sheet_ = false, show_h_ = false, syncing_ = false, dragging_ = false;
  bool spelling_ = true, grammar_ = true;
  ScrollBar vscroll_, hscroll_;
  Handler changed_, moved_, failed_;
  const uint64_t* clock_ = nullptr;
  uint64_t last_click_us_ = 0;
  Position last_click_;
  uint32_t click_count_ = 0;
  // The clipboard: the text other programs get, and the same with its formatting for a paste back into a document.
  wordprocessor::Document clip_;
  String clip_text_, clipboard_fallback_;
  // Proofing.
  List<UniquePointer<Proof>> proofs_;
  uint32_t next_proof_ = 0;
  proofing::IssueList issues_;
  proofing::UserDictionary ignored_;   // "Ignore All": for this document
  filesystem::IFileSystem* files_ = nullptr;
  // The context menu: the corrections for the underlined place it was opened on come before its standing items.
  ContextMenu context_;
  List<MenuItem*> offered_;            // the items of the corrections (taken out when the menu opens again)
  proofing::WordList suggestions_;
  Mark menu_mark_;
  uint32_t menu_paragraph_ = 0;
  MenuItem *cut_item_ = nullptr, *copy_item_ = nullptr, *paste_item_ = nullptr, *select_item_ = nullptr;
};

}  // namespace gui
