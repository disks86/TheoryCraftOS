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

// Presenter: slides for a talk. A presentation (Presentation/Deck.hpp) is a list of slides, each with text boxes, rectangles,
// ellipses, lines and pictures on a background, with speaker's notes and a transition. The window has the list of slides on the left
// (gui::SlideList), the slide being worked on in the middle (gui::SlideView) and its notes under it; Slide Show > Start from Beginning
// shows the slides full screen (gui::SlideShowView). Presentations are PowerPoint files (.pptx), which every other presentation program
// reads and writes. See docs/Presenter.md.
//
// Every command is in the menus, with its shortcut; the tool bar under the menus repeats the common ones and shows the state of the
// text and the tool in use. F6 moves the keyboard between the list, the slide, the notes and the tool bar.
#pragma once
#include "Desktop/ColorDialog.hpp"
#include "Desktop/DocumentFrame.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/PrintDialog.hpp"
#include "Desktop/PrintService.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Font/FontSet.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/SlideList.hpp"
#include "Gui/Controls/SlideShowView.hpp"
#include "Gui/Controls/SlideView.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "Gui/Controls/ToolButton.hpp"
#include "Presentation/Deck.hpp"

namespace desktop {

class Presenter : public DocumentFrame {
 public:
  static constexpr uint64_t kMaxFileBytes = 256ull * 1024 * 1024;
  static constexpr uint32_t kToolCount = 14;       // the buttons of the tool bar
  static constexpr uint32_t kPrintZoom = 200;      // slides are drawn for the printer at 192 dots to the inch
  static constexpr int32_t kNotesHeight = 96;

  explicit Presenter(allocators::IAllocator& allocator);
  ~Presenter();

  void set_file_system(filesystem::IFileSystem* fs) { fs_ = fs; }
  void set_file_dialog(FileDialog* dialog) { dialog_ = dialog; }
  void set_print_dialog(PrintDialog* dialog) { print_dialog_ = dialog; }
  void set_color_dialog(ColorDialog* dialog) { color_dialog_ = dialog; }
  void set_clock(const uint64_t* now_us) {
    view_.set_clock(now_us);
    list_.set_clock(now_us);
    show_.set_clock(now_us);
  }

  // True for the names of the files this application is the one to open (.pptx).
  static bool is_presentation_name(StringView path);
  bool new_presentation();
  bool open_file(StringView path);
  bool save_file(StringView path = StringView());
  void ask_open();
  void ask_save_as();
  void ask_print();
  void ask_picture();
  // Reads a picture file and puts it on the slide.
  bool insert_picture_file(StringView path);

  // --- Slides
  uint32_t slide_index() const { return view_.slide_index(); }
  void go_to_slide(uint32_t index);
  bool new_slide(presentation::SlideLayout layout);
  bool duplicate_slide();
  bool delete_slide();
  bool move_slide(uint32_t from, uint32_t to);

  // --- The slide show
  void start_show(uint32_t index);
  bool showing_slides() const { return showing_; }
  void set_zoom(uint32_t percent);   // 0: as large as fits

  bool modified() const { return deck_.modified(); }
  const presentation::Deck& deck() const { return deck_; }
  gui::SlideView& view() { return view_; }
  gui::SlideList& list() { return list_; }
  gui::SlideShowView& show() { return show_; }
  gui::TextEditor& notes() { return notes_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::Label& status_label() { return status_; }
  gui::Label& slide_label() { return slide_label_; }
  gui::Label& zoom_label() { return zoom_; }
  gui::DropDown& font_box() { return font_; }
  gui::DropDown& size_box() { return size_; }
  gui::ToolButton& tool(uint32_t index) { return *tools_[index % kToolCount]; }
  gui::ToolButton& tool(gui::ToolGlyph icon);
  gui::Panel& notes_panel() { return notes_panel_; }
  gui::ContextMenu& list_menu_for_test() { return list_menu_; }

  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return fs_ && !showing_ && !text.empty() && text[0] == '/'; }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override;
  bool on_key(const gui::KeyArgs& args) override;
  // The keyboard starts on the slide, not in the tool bar's first box.
  gui::Control* initial_focus() override { return showing_ ? static_cast<gui::Control*>(&show_) : static_cast<gui::Control*>(&view_); }

 protected:
  bool document_modified() const override { return deck_.modified(); }
  bool save_document() override { return save_file(); }
  void carry_out(Next next, StringView path) override;
  void say(StringView text) override { status_.set_text(text); }

 private:
  // The slides as pictures, for the print service.
  class Pages final : public IPrintPages {
   public:
    explicit Pages(Presenter& owner) : owner_(owner) {}
    ~Pages();
    uint32_t page_count() override;
    graphics::Surface page(uint32_t index) override;

   private:
    Presenter& owner_;
    ArrayView<uint32_t> pixels_;
  };
  // What the Color dialog is open for.
  enum class ColorFor : uint8_t { Text, Fill, Line, Background };
  // Where the Edit menu's commands go: the control the keyboard is in.
  enum class Target : uint8_t { Slide, List, Notes };

  template <void (Presenter::*Method)()>
  static void call(void* self, gui::Control&) { (static_cast<Presenter*>(self)->*Method)(); }
  template <uint32_t Index>
  static void on_tool(void* self, gui::Control&) { static_cast<Presenter*>(self)->tool_clicked(Index); }
  static void on_print_picked(void* self, gui::Control&);
  static void on_open_picked(void* self, gui::Control&);
  static void on_save_picked(void* self, gui::Control&);
  static void on_picture_picked(void* self, gui::Control&);
  static void on_color_picked(void* self, gui::Control&);

  void start_new();
  void show_open_dialog();
  bool read_document(StringView path);
  bool write_document(StringView path);
  [[nodiscard]] bool read_bytes(StringView path, ArrayView<uint8_t>* bytes, uint64_t* size, filesystem::Status* status);
  void tool_clicked(uint32_t index);
  Target target() const;
  // The list of slides changed: the views follow, and `select` is the slide shown.
  void slides_changed(uint32_t select);
  void sync_notes();
  void toggle_flag(uint8_t flag);
  void align(wordprocessor::Alignment alignment);
  void toggle_list(wordprocessor::ListKind kind);
  void set_family(wordprocessor::FontFamily family);
  void change_size(int32_t half_points);
  void font_picked();
  void size_picked();
  void ask_color(ColorFor what);
  void pick_tool(gui::SlideTool tool);
  void set_transition(presentation::Transition transition);
  void about();
  void tool_hint();
  void exit_now() { exit_requested(); }
  void save_now() { static_cast<void>(save_file()); }
  void new_now() { static_cast<void>(new_presentation()); }
  void undo();
  void redo();
  void cut();
  void copy();
  void paste();
  void erase();
  void duplicate();
  void select_all();
  void zoom_in();
  void zoom_out();
  void zoom_fit() { set_zoom(0); }
  void toggle_notes();
  void next_slide();
  void previous_slide();
  void new_content_slide() { static_cast<void>(new_slide(presentation::SlideLayout::TitleAndContent)); }
  void new_title_slide() { static_cast<void>(new_slide(presentation::SlideLayout::Title)); }
  void new_title_only_slide() { static_cast<void>(new_slide(presentation::SlideLayout::TitleOnly)); }
  void new_blank_slide() { static_cast<void>(new_slide(presentation::SlideLayout::Blank)); }
  void duplicate_slide_now() { static_cast<void>(duplicate_slide()); }
  void delete_slide_now() { static_cast<void>(delete_slide()); }
  void move_slide_up();
  void move_slide_down();
  void insert_text_box() { pick_tool(gui::SlideTool::TextBox); }
  void insert_rectangle() { pick_tool(gui::SlideTool::Rectangle); }
  void insert_ellipse() { pick_tool(gui::SlideTool::Ellipse); }
  void insert_line() { pick_tool(gui::SlideTool::Line); }
  void bold() { toggle_flag(wordprocessor::TextStyle::kBold); }
  void italic() { toggle_flag(wordprocessor::TextStyle::kItalic); }
  void underline() { toggle_flag(wordprocessor::TextStyle::kUnderline); }
  void strike() { toggle_flag(wordprocessor::TextStyle::kStrike); }
  void text_color() { ask_color(ColorFor::Text); }
  void sans_font() { set_family(wordprocessor::FontFamily::Sans); }
  void serif_font() { set_family(wordprocessor::FontFamily::Serif); }
  void mono_font() { set_family(wordprocessor::FontFamily::Mono); }
  void larger_text() { change_size(4); }
  void smaller_text() { change_size(-4); }
  void align_left() { align(wordprocessor::Alignment::Left); }
  void align_center() { align(wordprocessor::Alignment::Center); }
  void align_right() { align(wordprocessor::Alignment::Right); }
  void align_justify() { align(wordprocessor::Alignment::Justify); }
  void bullets() { toggle_list(wordprocessor::ListKind::Bullet); }
  void numbers() { toggle_list(wordprocessor::ListKind::Number); }
  void indent() { view_.change_indent(1); focus_view(); }
  void outdent() { view_.change_indent(-1); focus_view(); }
  void text_top() { view_.set_anchor(presentation::Anchor::Top); }
  void text_middle() { view_.set_anchor(presentation::Anchor::Middle); }
  void text_bottom() { view_.set_anchor(presentation::Anchor::Bottom); }
  void fill_color() { ask_color(ColorFor::Fill); }
  void no_fill() { view_.set_fill(0); }
  void line_color() { ask_color(ColorFor::Line); }
  void no_line() { view_.set_line(0); }
  void thicker_line() { view_.change_line_width(1); }
  void thinner_line() { view_.change_line_width(-1); }
  void to_front() { view_.bring_to_front(); }
  void to_back() { view_.send_to_back(); }
  void background_color() { ask_color(ColorFor::Background); }
  void background_everywhere();
  void no_transition() { set_transition(presentation::Transition::None); }
  void fade_transition() { set_transition(presentation::Transition::Fade); }
  void push_transition() { set_transition(presentation::Transition::Push); }
  void wipe_transition() { set_transition(presentation::Transition::Wipe); }
  void transition_everywhere();
  void show_from_start() { start_show(0); }
  void show_from_here() { start_show(view_.slide_index()); }
  void show_finished();
  void show_moved();
  void edited();          // the presentation changed
  void moved();           // the selection, the caret, the tool or the zoom changed
  void failed();          // a change could not be made
  void slide_changed();   // the slide view went to another slide by itself (Page Up and Down, undo)
  void list_picked();     // the user picked a slide in the list
  void list_activated();
  void list_move();
  void notes_edited();
  void update_menus();
  void update_list_menu();
  void update_tool_bar();
  void update_status();
  void focus_view();
  bool can_open() const { return dialog_ && fs_; }
  bool can_save() const { return fs_ && (!path().empty() || dialog_); }
  bool can_print() const { return print_dialog_ != nullptr; }
  void release_preview();

  font::FontSet fonts_;                // the fonts slides are set in (the system's bundled ones, read when text is first shown)
  presentation::Deck deck_;
  gui::MenuBar menu_;
  gui::Panel tool_bar_;
  gui::DropDown font_, size_;
  gui::Label gap1_, gap2_, gap3_, gap4_, gap5_, gap6_;   // the space between the groups of the tool bar
  gui::ToolButton new_slide_, text_box_, rectangle_, ellipse_, line_, bold_, italic_, underline_, left_, center_, right_, bullets_, numbers_, play_;
  gui::ToolButton* tools_[kToolCount];
  gui::Panel status_bar_;
  gui::Label status_, slide_label_, zoom_;
  gui::SlideList list_;
  gui::ContextMenu list_menu_;         // of a slide in the list
  gui::MenuItem *list_delete_item_ = nullptr, *list_up_item_ = nullptr, *list_down_item_ = nullptr;
  gui::Panel notes_panel_;
  gui::Label notes_label_;
  gui::TextEditor notes_;
  gui::SlideView view_;
  gui::SlideShowView show_;
  gui::MenuItem *open_item_ = nullptr, *save_item_ = nullptr, *save_as_item_ = nullptr, *print_item_ = nullptr;
  gui::MenuItem *undo_item_ = nullptr, *redo_item_ = nullptr, *cut_item_ = nullptr, *copy_item_ = nullptr, *paste_item_ = nullptr, *delete_item_ = nullptr;
  gui::MenuItem *duplicate_item_ = nullptr, *select_all_item_ = nullptr;
  gui::MenuItem *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr, *fit_item_ = nullptr, *notes_item_ = nullptr, *next_item_ = nullptr, *previous_item_ = nullptr;
  gui::MenuItem *picture_item_ = nullptr, *delete_slide_item_ = nullptr, *up_item_ = nullptr, *down_item_ = nullptr, *background_item_ = nullptr;
  gui::MenuItem *transition_items_[4] = {};
  gui::MenuItem *bold_item_ = nullptr, *italic_item_ = nullptr, *underline_item_ = nullptr, *strike_item_ = nullptr, *color_item_ = nullptr;
  gui::MenuItem *sans_item_ = nullptr, *serif_item_ = nullptr, *mono_item_ = nullptr, *larger_item_ = nullptr, *smaller_item_ = nullptr;
  gui::MenuItem *left_item_ = nullptr, *center_item_ = nullptr, *right_item_ = nullptr, *justify_item_ = nullptr, *bullets_item_ = nullptr, *numbers_item_ = nullptr;
  gui::MenuItem *indent_item_ = nullptr, *outdent_item_ = nullptr, *top_item_ = nullptr, *middle_item_ = nullptr, *bottom_item_ = nullptr;
  gui::MenuItem *fill_item_ = nullptr, *no_fill_item_ = nullptr, *line_item_ = nullptr, *no_line_item_ = nullptr, *thicker_item_ = nullptr, *thinner_item_ = nullptr;
  gui::MenuItem *front_item_ = nullptr, *back_item_ = nullptr;
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  PrintDialog* print_dialog_ = nullptr;
  ColorDialog* color_dialog_ = nullptr;
  ColorFor color_for_ = ColorFor::Text;
  bool welcome_ = false;                 // the status bar still has the line a new window starts with
  bool hinting_ = false;                 // the status bar shows what a button of the tool bar does
  bool syncing_ = false;                 // the tool bar's boxes or the notes are being set from the presentation: their changes are not commands
  bool showing_ = false;                 // the slide show is on
  bool notes_shown_ = true;
  bool show_was_fullscreen_ = false;
  ArrayView<uint32_t> preview_pixels_;   // the slide shown, small, for the Print dialog's preview
  graphics::Surface preview_;
  presentation::SlidePainter print_painter_;
};

}  // namespace desktop
