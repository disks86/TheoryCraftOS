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

#include "Desktop/Presenter.hpp"

#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Presentation/Pptx.hpp"
#include "Utility/AllocatedView.hpp"

namespace desktop {

using namespace gui;
using filesystem::IFile;
using filesystem::OpenMode;
using presentation::Anchor;
using presentation::Deck;
using presentation::Shape;
using presentation::ShapeKind;
using presentation::Slide;
using presentation::SlideEdit;
using presentation::SlideLayout;
using presentation::SlidePainter;
using presentation::Transition;
using wordprocessor::Alignment;
using wordprocessor::ListKind;
using wordprocessor::ParagraphStyle;
using wordprocessor::TextStyle;
namespace text_mask = wordprocessor::text_mask;
namespace paragraph_mask = wordprocessor::paragraph_mask;
using FileStatus = filesystem::Status;
using DeckStatus = wordprocessor::Status;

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

bool has_extension(StringView path, StringView extension) {
  if (path.size() <= extension.size()) return false;
  const StringView tail = path.substr(path.size() - extension.size());
  for (uint64_t i = 0; i < extension.size(); ++i) {
    const char c = tail[i];
    if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != extension[i]) return false;
  }
  return true;
}

const FileDialog::Filter kFilters[] = {{"PowerPoint Presentations", "pptx"}, {"All Files", "*"}};
const FileDialog::Filter kPictureFilters[] = {{"Pictures", "png;jpg;jpeg;bmp;gif;qoi;tga;tif;tiff;webp;ppm;pnm"}, {"All Files", "*"}};

// The families and sizes the tool bar offers, in the order of wordprocessor::FontFamily and of the points.
constexpr StringView kFamilies[] = {"Sans Serif", "Serif", "Monospace"};
constexpr uint16_t kSizes[] = {10, 12, 14, 16, 18, 20, 24, 28, 32, 36, 40, 44, 48, 54, 60, 72, 96};
constexpr uint32_t kZooms[] = {25, 50, 75, 100, 125, 150, 200, 300, 400};
constexpr uint32_t kZoomCount = sizeof(kZooms) / sizeof(kZooms[0]);
constexpr int32_t kPrintSide = 2560, kPreviewSide = 320;   // pixels: the longer side of a printed slide, and of the dialog's preview

uint32_t g_presentations = 0;   // numbers the new presentations: "Presentation 1", "Presentation 2"...

// The zoom at which a slide is at most `side` pixels on its longer side, and not over `limit`.
uint32_t zoom_within(const Deck& deck, int32_t side, uint32_t limit) {
  const uint32_t fit = SlidePainter::fit_zoom(deck, side, side);
  return SlidePainter::clamp_zoom(fit < limit ? fit : limit);
}

// A surface over `pixels` for a slide at `zoom`. Not valid if there are too few pixels.
graphics::Surface slide_surface(const Deck& deck, uint32_t zoom, ArrayView<uint32_t> pixels) {
  graphics::Surface surface;
  const int32_t width = SlidePainter::to_pixels(deck.width(), zoom), height = SlidePainter::to_pixels(deck.height(), zoom);
  if (width <= 0 || height <= 0 || pixels.size() < uint64_t(width) * uint64_t(height)) [[unlikely]] return surface;
  surface.pixels = pixels;
  surface.width = surface.pitch = static_cast<uint32_t>(width);
  surface.height = static_cast<uint32_t>(height);
  return surface;
}

uint64_t slide_pixels(const Deck& deck, uint32_t zoom) {
  const int32_t width = SlidePainter::to_pixels(deck.width(), zoom), height = SlidePainter::to_pixels(deck.height(), zoom);
  return width > 0 && height > 0 ? uint64_t(width) * uint64_t(height) : 0;
}

}  // namespace

bool Presenter::is_presentation_name(StringView path) { return has_extension(path, ".pptx"); }

Presenter::Presenter(allocators::IAllocator& allocator)
    : DocumentFrame(allocator, "Presenter", "Presentation", &g_presentations),
      fonts_(allocator),
      deck_(allocator),
      menu_(allocator),
      tool_bar_(allocator),
      font_(allocator),
      size_(allocator),
      gap1_(allocator),
      gap2_(allocator),
      gap3_(allocator),
      gap4_(allocator),
      gap5_(allocator),
      gap6_(allocator),
      new_slide_(allocator, ToolGlyph::NewSlide),
      text_box_(allocator, ToolGlyph::TextBox),
      rectangle_(allocator, ToolGlyph::Rectangle),
      ellipse_(allocator, ToolGlyph::Ellipse),
      line_(allocator, ToolGlyph::Line),
      bold_(allocator, ToolGlyph::Bold),
      italic_(allocator, ToolGlyph::Italic),
      underline_(allocator, ToolGlyph::Underline),
      left_(allocator, ToolGlyph::AlignLeft),
      center_(allocator, ToolGlyph::AlignCenter),
      right_(allocator, ToolGlyph::AlignRight),
      bullets_(allocator, ToolGlyph::Bullets),
      numbers_(allocator, ToolGlyph::Numbers),
      play_(allocator, ToolGlyph::Play),
      tools_{&new_slide_, &text_box_, &rectangle_, &ellipse_, &line_, &bold_, &italic_, &underline_, &left_, &center_, &right_, &bullets_, &numbers_, &play_},
      status_bar_(allocator),
      status_(allocator),
      slide_label_(allocator),
      zoom_(allocator),
      list_(allocator, deck_, fonts_),
      list_menu_(allocator),
      notes_panel_(allocator),
      notes_label_(allocator),
      notes_(allocator),
      view_(allocator, deck_, fonts_),
      show_(allocator, deck_, fonts_),
      print_painter_(allocator, fonts_) {
  set_bounds({60, 30, 1040, 680});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);
  // (a presentation always has a slide; if there is no memory even for the first one the views show none and every command says so)
  static_cast<void>(deck_.reset());

  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&call<&Presenter::update_menus>, this));
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New", {&call<&Presenter::new_now>, this}, "Ctrl+N");
    open_item_ = file->add_item("Open...", {&call<&Presenter::ask_open>, this}, "Ctrl+O");
    save_item_ = file->add_item("Save", {&call<&Presenter::save_now>, this}, "Ctrl+S");
    save_as_item_ = file->add_item("Save As...", {&call<&Presenter::ask_save_as>, this}, "Ctrl+Shift+S");
    file->add_separator();
    print_item_ = file->add_item("Print...", {&call<&Presenter::ask_print>, this}, "Ctrl+P");
    file->add_separator();
    file->add_item("Exit", {&call<&Presenter::exit_now>, this});   // (the presentation goes with its window, so this is Exit and not Close)
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    undo_item_ = edit->add_item("Undo", {&call<&Presenter::undo>, this}, "Ctrl+Z");
    redo_item_ = edit->add_item("Redo", {&call<&Presenter::redo>, this}, "Ctrl+Y");
    edit->add_separator();
    cut_item_ = edit->add_item("Cut", {&call<&Presenter::cut>, this}, "Ctrl+X");
    copy_item_ = edit->add_item("Copy", {&call<&Presenter::copy>, this}, "Ctrl+C");
    paste_item_ = edit->add_item("Paste", {&call<&Presenter::paste>, this}, "Ctrl+V");
    delete_item_ = edit->add_item("Delete", {&call<&Presenter::erase>, this}, "Del");
    duplicate_item_ = edit->add_item("Duplicate", {&call<&Presenter::duplicate>, this}, "Ctrl+D");
    edit->add_separator();
    select_all_item_ = edit->add_item("Select All", {&call<&Presenter::select_all>, this}, "Ctrl+A");
  }
  if (Menu* view = menu_.add_menu("View")) {
    zoom_in_item_ = view->add_item("Zoom In", {&call<&Presenter::zoom_in>, this}, "Ctrl+=");
    zoom_out_item_ = view->add_item("Zoom Out", {&call<&Presenter::zoom_out>, this}, "Ctrl+-");
    fit_item_ = view->add_item("Fit Slide to Window", {&call<&Presenter::zoom_fit>, this}, "Ctrl+0");
    view->add_separator();
    notes_item_ = view->add_item("Notes", {&call<&Presenter::toggle_notes>, this});
    view->add_separator();
    next_item_ = view->add_item("Next Slide", {&call<&Presenter::next_slide>, this}, "Page Down");
    previous_item_ = view->add_item("Previous Slide", {&call<&Presenter::previous_slide>, this}, "Page Up");
  }
  if (Menu* insert = menu_.add_menu("Insert")) {
    insert->add_item("New Slide", {&call<&Presenter::new_content_slide>, this}, "Ctrl+M");
    insert->add_item("Title Slide", {&call<&Presenter::new_title_slide>, this});
    insert->add_item("Slide with Title Only", {&call<&Presenter::new_title_only_slide>, this});
    insert->add_item("Blank Slide", {&call<&Presenter::new_blank_slide>, this});
    insert->add_item("Duplicate Slide", {&call<&Presenter::duplicate_slide_now>, this});
    insert->add_separator();
    insert->add_item("Text Box", {&call<&Presenter::insert_text_box>, this});
    insert->add_item("Rectangle", {&call<&Presenter::insert_rectangle>, this});
    insert->add_item("Ellipse", {&call<&Presenter::insert_ellipse>, this});
    insert->add_item("Line", {&call<&Presenter::insert_line>, this});
    picture_item_ = insert->add_item("Picture...", {&call<&Presenter::ask_picture>, this});
  }
  if (Menu* slide = menu_.add_menu("Slide")) {
    delete_slide_item_ = slide->add_item("Delete Slide", {&call<&Presenter::delete_slide_now>, this});
    up_item_ = slide->add_item("Move Slide Up", {&call<&Presenter::move_slide_up>, this}, "Ctrl+Up");
    down_item_ = slide->add_item("Move Slide Down", {&call<&Presenter::move_slide_down>, this}, "Ctrl+Down");
    slide->add_separator();
    background_item_ = slide->add_item("Background Color...", {&call<&Presenter::background_color>, this});
    slide->add_item("Apply Background to All Slides", {&call<&Presenter::background_everywhere>, this});
    slide->add_separator();
    transition_items_[0] = slide->add_item("No Transition", {&call<&Presenter::no_transition>, this});
    transition_items_[1] = slide->add_item("Fade In", {&call<&Presenter::fade_transition>, this});
    transition_items_[2] = slide->add_item("Push In", {&call<&Presenter::push_transition>, this});
    transition_items_[3] = slide->add_item("Wipe In", {&call<&Presenter::wipe_transition>, this});
    slide->add_item("Apply Transition to All Slides", {&call<&Presenter::transition_everywhere>, this});
  }
  if (Menu* format = menu_.add_menu("Format")) {
    bold_item_ = format->add_item("Bold", {&call<&Presenter::bold>, this}, "Ctrl+B");
    italic_item_ = format->add_item("Italic", {&call<&Presenter::italic>, this}, "Ctrl+I");
    underline_item_ = format->add_item("Underline", {&call<&Presenter::underline>, this}, "Ctrl+U");
    strike_item_ = format->add_item("Strikethrough", {&call<&Presenter::strike>, this});
    color_item_ = format->add_item("Text Color...", {&call<&Presenter::text_color>, this});
    format->add_separator();
    sans_item_ = format->add_item("Sans Serif Font", {&call<&Presenter::sans_font>, this});
    serif_item_ = format->add_item("Serif Font", {&call<&Presenter::serif_font>, this});
    mono_item_ = format->add_item("Monospace Font", {&call<&Presenter::mono_font>, this});
    larger_item_ = format->add_item("Larger Text", {&call<&Presenter::larger_text>, this}, "Ctrl+]");
    smaller_item_ = format->add_item("Smaller Text", {&call<&Presenter::smaller_text>, this}, "Ctrl+[");
  }
  if (Menu* paragraph = menu_.add_menu("Paragraph")) {
    left_item_ = paragraph->add_item("Align Left", {&call<&Presenter::align_left>, this}, "Ctrl+L");
    center_item_ = paragraph->add_item("Center", {&call<&Presenter::align_center>, this}, "Ctrl+E");
    right_item_ = paragraph->add_item("Align Right", {&call<&Presenter::align_right>, this}, "Ctrl+R");
    justify_item_ = paragraph->add_item("Justify", {&call<&Presenter::align_justify>, this}, "Ctrl+J");
    paragraph->add_separator();
    bullets_item_ = paragraph->add_item("Bulleted List", {&call<&Presenter::bullets>, this});
    numbers_item_ = paragraph->add_item("Numbered List", {&call<&Presenter::numbers>, this});
    indent_item_ = paragraph->add_item("Increase Indent", {&call<&Presenter::indent>, this});
    outdent_item_ = paragraph->add_item("Decrease Indent", {&call<&Presenter::outdent>, this});
    paragraph->add_separator();
    top_item_ = paragraph->add_item("Text at Top", {&call<&Presenter::text_top>, this});
    middle_item_ = paragraph->add_item("Text in Middle", {&call<&Presenter::text_middle>, this});
    bottom_item_ = paragraph->add_item("Text at Bottom", {&call<&Presenter::text_bottom>, this});
  }
  if (Menu* shape = menu_.add_menu("Shape")) {
    fill_item_ = shape->add_item("Fill Color...", {&call<&Presenter::fill_color>, this});
    no_fill_item_ = shape->add_item("No Fill", {&call<&Presenter::no_fill>, this});
    line_item_ = shape->add_item("Line Color...", {&call<&Presenter::line_color>, this});
    no_line_item_ = shape->add_item("No Line", {&call<&Presenter::no_line>, this});
    thicker_item_ = shape->add_item("Thicker Line", {&call<&Presenter::thicker_line>, this});
    thinner_item_ = shape->add_item("Thinner Line", {&call<&Presenter::thinner_line>, this});
    shape->add_separator();
    front_item_ = shape->add_item("Bring to Front", {&call<&Presenter::to_front>, this});
    back_item_ = shape->add_item("Send to Back", {&call<&Presenter::to_back>, this});
  }
  if (Menu* show = menu_.add_menu("Slide Show")) {
    show->add_item("Start from Beginning", {&call<&Presenter::show_from_start>, this}, "F5");
    show->add_item("Start from Current Slide", {&call<&Presenter::show_from_here>, this}, "Shift+F5");
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Presenter", {&call<&Presenter::about>, this});
  // Ten titles, three of them starting with S: each gets its letter here, as handing them out in order leaves none for Help.
  static constexpr char kTitleKeys[] = {'f', 'e', 'v', 'i', 's', 'o', 'p', 'a', 'w', 'h'};
  for (uint32_t m = 0; m < menu_.menu_count() && m < sizeof(kTitleKeys); ++m) menu_.menu(m)->set_title_access_key(kTitleKeys[m]);

  // The tool bar: slides and shapes, the font and its size, the text's styles, the slide show.
  tool_bar_.set_dock(DockStyle::Top);
  tool_bar_.set_size(0, 30);
  tool_bar_.set_padding(Insets::all(3));
  for (const StringView& family : kFamilies) font_.add_item(family);
  String number(allocator);
  for (const uint16_t points : kSizes) {
    number.clear();
    number.append_uint(points);
    size_.add_item(number.view());
  }
  // (these two run where they are fired: the boxes are also set from the presentation, which must not come back as a command)
  font_.on_selection_changed(Handler::immediate(&call<&Presenter::font_picked>, this));
  size_.on_selection_changed(Handler::immediate(&call<&Presenter::size_picked>, this));
  auto place = [&](Control& control, int32_t width) {
    control.set_dock(DockStyle::Left);
    control.set_size(width, 0);
    tool_bar_.add(&control);
  };
  static constexpr void (*kToolHandlers[kToolCount])(void*, Control&) = {&on_tool<0>, &on_tool<1>, &on_tool<2>, &on_tool<3>, &on_tool<4>,  &on_tool<5>,  &on_tool<6>,
                                                                        &on_tool<7>, &on_tool<8>, &on_tool<9>, &on_tool<10>, &on_tool<11>, &on_tool<12>, &on_tool<13>};
  for (uint32_t i = 0; i < kToolCount; ++i) {
    tools_[i]->on_click({kToolHandlers[i], this});
    tools_[i]->on_hint_changed(Handler::immediate(&call<&Presenter::tool_hint>, this));
    place(*tools_[i], ToolButton::kSize);
    if (i == 0) place(gap1_, 8);
    if (i == 4) {
      place(gap2_, 8);
      place(font_, 120);
      place(size_, 56);
      place(gap3_, 8);
    }
    if (i == 7) place(gap4_, 8);
    if (i == 10) place(gap5_, 8);
    if (i == 12) place(gap6_, 8);
  }

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  zoom_.set_dock(DockStyle::Right);
  zoom_.set_size(56, 0);
  slide_label_.set_dock(DockStyle::Right);
  slide_label_.set_size(130, 0);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&zoom_);
  status_bar_.add(&slide_label_);
  status_bar_.add(&status_);

  list_.set_dock(DockStyle::Left);
  list_.set_size(224, 0);
  list_.on_selection_changed(Handler::immediate(&call<&Presenter::list_picked>, this));
  list_.on_activated(Handler::immediate(&call<&Presenter::list_activated>, this));
  list_.on_delete_requested(Handler::immediate(&call<&Presenter::delete_slide_now>, this));
  list_.on_move_requested(Handler::immediate(&call<&Presenter::list_move>, this));
  // What can be done to a slide, where the slide is (all of it is in the Insert and Slide menus too).
  list_menu_.add_item("New Slide", {&call<&Presenter::new_content_slide>, this});
  list_menu_.add_item("Duplicate Slide", {&call<&Presenter::duplicate_slide_now>, this});
  list_delete_item_ = list_menu_.add_item("Delete Slide", {&call<&Presenter::delete_slide_now>, this});
  list_menu_.add_separator();
  list_up_item_ = list_menu_.add_item("Move Slide Up", {&call<&Presenter::move_slide_up>, this});
  list_down_item_ = list_menu_.add_item("Move Slide Down", {&call<&Presenter::move_slide_down>, this});
  list_menu_.on_opening(Handler::immediate(&call<&Presenter::update_list_menu>, this));
  list_.set_context_menu(&list_menu_);

  // The speaker's notes of the slide shown, under it.
  notes_panel_.set_dock(DockStyle::Bottom);
  notes_panel_.set_size(0, kNotesHeight);
  notes_panel_.set_padding(Insets::all(2));
  notes_label_.set_text("Notes for the speaker:");
  notes_label_.set_dock(DockStyle::Top);
  notes_label_.set_size(0, 18);
  notes_.set_dock(DockStyle::Fill);
  notes_.set_max_length(static_cast<uint32_t>(Slide::kMaxNotesBytes));
  notes_.on_changed(Handler::immediate(&call<&Presenter::notes_edited>, this));
  notes_panel_.add(&notes_label_);
  notes_panel_.add(&notes_);

  view_.set_dock(DockStyle::Fill);
  view_.on_changed(Handler::immediate(&call<&Presenter::edited>, this));
  view_.on_selection_changed(Handler::immediate(&call<&Presenter::moved>, this));
  view_.on_slide_changed(Handler::immediate(&call<&Presenter::slide_changed>, this));
  view_.on_failed(Handler::immediate(&call<&Presenter::failed>, this));

  // The slide show takes the whole window while it runs.
  show_.set_dock(DockStyle::Fill);
  show_.set_visible(false);
  show_.on_finished(Handler::immediate(&call<&Presenter::show_finished>, this));
  show_.on_slide_changed(Handler::immediate(&call<&Presenter::show_moved>, this));

  add(&menu_);
  add(&tool_bar_);
  add(&status_bar_);
  add(&list_);
  add(&notes_panel_);
  add(&view_);   // Fill goes last
  add(&show_);   // (hidden but for the show, when it is the only one shown)
  view_.deck_changed();
  list_.deck_changed();
  sync_notes();
  moved();
  say("Click a title to type in it, or choose Open from the File menu.");
  welcome_ = true;
}

Presenter::~Presenter() { release_preview(); }

void Presenter::release_preview() {
  if (print_dialog_ && preview_.valid()) print_dialog_->set_picture(nullptr);
  release_view(allocator(), preview_pixels_);
  preview_pixels_ = ArrayView<uint32_t>();
  preview_ = graphics::Surface();
}

void Presenter::focus_view() {
  if (showing_) return;
  if (Window* w = window()) w->set_focus(&view_);
}

ToolButton& Presenter::tool(ToolGlyph icon) {
  for (ToolButton* button : tools_)
    if (button->icon() == icon) return *button;
  return *tools_[0];
}

Presenter::Target Presenter::target() const { return notes_.focused() ? Target::Notes : list_.focused() ? Target::List : Target::Slide; }

// --- What the menus, the tool bar and the status bar show -------------------------------------------------------------------------------

// The items that cannot work right now are disabled (and say so by being grey) instead of answering with a message; the ones that are a
// state of the text, the shape or the slide are ticked.
void Presenter::update_menus() {
  UiGuard lock(this);
  const Target where = target();
  const bool on_slide = where == Target::Slide, in_notes = where == Target::Notes, in_list = where == Target::List;
  const uint32_t count = deck_.slide_count(), index = view_.slide_index();
  const bool has_slide = index < count;
  const Shape* shape = view_.selected();
  const bool text = view_.has_text_target();
  if (open_item_) open_item_->set_enabled(can_open());
  if (save_item_) save_item_->set_enabled(can_save());
  if (save_as_item_) save_as_item_->set_enabled(can_open());
  if (print_item_) print_item_->set_enabled(can_print());
  if (undo_item_) undo_item_->set_enabled(deck_.can_undo());
  if (redo_item_) redo_item_->set_enabled(deck_.can_redo());
  const bool can_take = in_notes ? notes_.has_selection() : on_slide && view_.can_copy();
  if (cut_item_) cut_item_->set_enabled(can_take);
  if (copy_item_) copy_item_->set_enabled(can_take);
  if (paste_item_) paste_item_->set_enabled(in_notes || (on_slide && view_.can_paste()));
  if (delete_item_) delete_item_->set_enabled(in_list ? count > 1 : can_take);
  if (duplicate_item_) duplicate_item_->set_enabled(in_list ? has_slide : on_slide && shape && !view_.editing());
  if (select_all_item_) select_all_item_->set_enabled(!in_list);
  if (zoom_in_item_) zoom_in_item_->set_enabled(view_.zoom() < kZooms[kZoomCount - 1]);
  if (zoom_out_item_) zoom_out_item_->set_enabled(view_.zoom() > kZooms[0]);
  if (fit_item_) fit_item_->set_checked(view_.fitted());
  if (notes_item_) notes_item_->set_checked(notes_shown_);
  if (next_item_) next_item_->set_enabled(index + 1 < count);
  if (previous_item_) previous_item_->set_enabled(index > 0);
  if (picture_item_) picture_item_->set_enabled(can_open());
  if (delete_slide_item_) delete_slide_item_->set_enabled(count > 1);
  if (up_item_) up_item_->set_enabled(index > 0);
  if (down_item_) down_item_->set_enabled(index + 1 < count);
  if (background_item_) background_item_->set_enabled(color_dialog_ != nullptr && has_slide);
  for (uint32_t i = 0; i < 4; ++i)
    if (transition_items_[i]) transition_items_[i]->set_checked(has_slide && static_cast<uint32_t>(deck_.slide(index).transition) == i);

  uint32_t same = 0;
  const TextStyle style = view_.text_style(&same);
  MenuItem* const text_items[] = {bold_item_, italic_item_, underline_item_, strike_item_, sans_item_, serif_item_, mono_item_, left_item_, center_item_,
                                  right_item_, justify_item_, bullets_item_, numbers_item_, indent_item_, top_item_, middle_item_, bottom_item_};
  for (MenuItem* item : text_items)
    if (item) item->set_enabled(text);
  if (bold_item_) bold_item_->set_checked(text && (same & text_mask::kBold) && style.bold());
  if (italic_item_) italic_item_->set_checked(text && (same & text_mask::kItalic) && style.italic());
  if (underline_item_) underline_item_->set_checked(text && (same & text_mask::kUnderline) && style.underline());
  if (strike_item_) strike_item_->set_checked(text && (same & text_mask::kStrike) && style.strike());
  if (color_item_) color_item_->set_enabled(text && color_dialog_ != nullptr);
  const bool one_family = text && (same & text_mask::kFamily) != 0;
  if (sans_item_) sans_item_->set_checked(one_family && style.family == wordprocessor::FontFamily::Sans);
  if (serif_item_) serif_item_->set_checked(one_family && style.family == wordprocessor::FontFamily::Serif);
  if (mono_item_) mono_item_->set_checked(one_family && style.family == wordprocessor::FontFamily::Mono);
  if (larger_item_) larger_item_->set_enabled(text && style.size < TextStyle::kMaxSize);
  if (smaller_item_) smaller_item_->set_enabled(text && style.size > TextStyle::kMinSize);
  uint32_t paragraph_same = 0;
  const ParagraphStyle paragraph = view_.paragraph_style(&paragraph_same);
  const bool aligned = text && (paragraph_same & paragraph_mask::kAlignment) != 0, listed = text && (paragraph_same & paragraph_mask::kList) != 0;
  if (left_item_) left_item_->set_checked(aligned && paragraph.alignment == Alignment::Left);
  if (center_item_) center_item_->set_checked(aligned && paragraph.alignment == Alignment::Center);
  if (right_item_) right_item_->set_checked(aligned && paragraph.alignment == Alignment::Right);
  if (justify_item_) justify_item_->set_checked(aligned && paragraph.alignment == Alignment::Justify);
  if (bullets_item_) bullets_item_->set_checked(listed && paragraph.list == ListKind::Bullet);
  if (numbers_item_) numbers_item_->set_checked(listed && paragraph.list == ListKind::Number);
  if (outdent_item_) outdent_item_->set_enabled(text && (paragraph.left_indent != 0 || !(paragraph_same & paragraph_mask::kLeftIndent)));
  const bool anchored = text && shape != nullptr;
  if (top_item_) top_item_->set_checked(anchored && shape->anchor == Anchor::Top);
  if (middle_item_) middle_item_->set_checked(anchored && shape->anchor == Anchor::Middle);
  if (bottom_item_) bottom_item_->set_checked(anchored && shape->anchor == Anchor::Bottom);

  // A line has no inside to fill, a picture neither fill nor outline.
  const bool fillable = shape && shape->kind != ShapeKind::Line && shape->kind != ShapeKind::Picture;
  const bool outlined = shape && shape->kind != ShapeKind::Picture;
  const bool has_line = outlined && (shape->line >> 24) != 0;
  if (fill_item_) fill_item_->set_enabled(fillable && color_dialog_ != nullptr);
  if (no_fill_item_) {
    no_fill_item_->set_enabled(fillable);
    no_fill_item_->set_checked(fillable && (shape->fill >> 24) == 0);
  }
  if (line_item_) line_item_->set_enabled(outlined && color_dialog_ != nullptr);
  if (no_line_item_) {
    // (a line that is not drawn would be a shape nobody can see)
    no_line_item_->set_enabled(outlined && shape->kind != ShapeKind::Line);
    no_line_item_->set_checked(outlined && !has_line);
  }
  if (thicker_item_) thicker_item_->set_enabled(has_line && shape->line_width < Shape::kMaxLineWidth);
  if (thinner_item_) thinner_item_->set_enabled(has_line && shape->line_width > Shape::kDefaultLineWidth / 2);
  if (front_item_) front_item_->set_enabled(view_.can_bring_to_front());
  if (back_item_) back_item_->set_enabled(view_.can_send_to_back());
}

void Presenter::update_list_menu() {
  UiGuard lock(this);
  const uint32_t count = deck_.slide_count(), index = view_.slide_index();
  if (list_delete_item_) list_delete_item_->set_enabled(count > 1);
  if (list_up_item_) list_up_item_->set_enabled(index > 0);
  if (list_down_item_) list_down_item_->set_enabled(index + 1 < count);
}

void Presenter::update_tool_bar() {
  const bool text = view_.has_text_target();
  uint32_t same = 0;
  const TextStyle style = view_.text_style(&same);
  uint32_t paragraph_same = 0;
  const ParagraphStyle paragraph = view_.paragraph_style(&paragraph_same);
  const bool aligned = text && (paragraph_same & paragraph_mask::kAlignment) != 0, listed = text && (paragraph_same & paragraph_mask::kList) != 0;
  ToolButton* const text_tools[] = {&bold_, &italic_, &underline_, &left_, &center_, &right_, &bullets_, &numbers_};
  for (ToolButton* button : text_tools)
    if (button->enabled() != text) button->set_enabled(text);
  if (font_.enabled() != text) font_.set_enabled(text);
  if (size_.enabled() != text) size_.set_enabled(text);
  bold_.set_checked(text && (same & text_mask::kBold) && style.bold());
  italic_.set_checked(text && (same & text_mask::kItalic) && style.italic());
  underline_.set_checked(text && (same & text_mask::kUnderline) && style.underline());
  left_.set_checked(aligned && paragraph.alignment == Alignment::Left);
  center_.set_checked(aligned && paragraph.alignment == Alignment::Center);
  right_.set_checked(aligned && paragraph.alignment == Alignment::Right);
  bullets_.set_checked(listed && paragraph.list == ListKind::Bullet);
  numbers_.set_checked(listed && paragraph.list == ListKind::Number);
  // The tool that draws the next shape stays down until the shape is drawn.
  const SlideTool tool = view_.tool();
  text_box_.set_checked(tool == SlideTool::TextBox);
  rectangle_.set_checked(tool == SlideTool::Rectangle);
  ellipse_.set_checked(tool == SlideTool::Ellipse);
  line_.set_checked(tool == SlideTool::Line);
  // The boxes show the font and the size when all of the selection has one (and nothing when it is mixed, or a size the list lacks).
  int32_t size_index = -1;
  for (uint32_t i = 0; i < sizeof(kSizes) / sizeof(kSizes[0]); ++i)
    if (text && (same & text_mask::kSize) && style.size == kSizes[i] * 2) size_index = static_cast<int32_t>(i);
  const bool was = syncing_;
  syncing_ = true;
  font_.set_selected_index(text && (same & text_mask::kFamily) ? static_cast<int32_t>(static_cast<uint32_t>(style.family) % 3) : -1);
  size_.set_selected_index(size_index);
  syncing_ = was;
}

void Presenter::update_status() {
  String text(allocator()), first(allocator()), second(allocator());
  first.append_uint(uint64_t{view_.slide_index()} + 1);
  second.append_uint(deck_.slide_count() ? deck_.slide_count() : 1);
  format_message(&text, "Slide %1 of %2", first.view(), second.view());
  if (!text.view().equals(slide_label_.text())) slide_label_.set_text(text.view());
  text.clear();
  text.append_uint(view_.zoom());
  text.push_back('%');
  if (!text.view().equals(zoom_.text())) zoom_.set_text(text.view());
}

// The notes box shows the notes of the slide in the view.
void Presenter::sync_notes() {
  const uint32_t index = view_.slide_index();
  const StringView notes = index < deck_.slide_count() ? deck_.slide(index).notes.view() : StringView();
  if (notes.equals(notes_.text())) return;
  const bool was = syncing_;
  syncing_ = true;
  static_cast<void>(notes_.set_text(notes));   // (a failure leaves the box as it was: the slide keeps its notes)
  syncing_ = was;
}

void Presenter::edited() {
  UiGuard lock(this);
  if (welcome_) {   // (the invitation has been taken up)
    welcome_ = false;
    say(StringView());
  }
  list_.deck_changed();
  if (list_.selected_index() != view_.slide_index()) list_.select(view_.slide_index());
  sync_notes();   // (undo and redo change them too)
  update_status();
  update_tool_bar();
}

void Presenter::moved() {
  UiGuard lock(this);
  update_tool_bar();
  update_status();
  update_menus();
}

void Presenter::slide_changed() {
  UiGuard lock(this);
  if (list_.selected_index() != view_.slide_index()) list_.select(view_.slide_index());
  sync_notes();
  moved();
}

void Presenter::list_picked() {
  UiGuard lock(this);
  // (ending the editing of a shape's text may change the presentation - an empty new text box goes - and that brings the list back to the
  // slide the view still shows: so the slide that was picked is noted first)
  const uint32_t wanted = list_.selected_index();
  view_.end_text_edit();
  deck_.break_typing();
  view_.show_slide(wanted);
  if (list_.selected_index() != view_.slide_index()) list_.select(view_.slide_index());
  sync_notes();
  moved();
}

void Presenter::list_activated() { focus_view(); }

void Presenter::list_move() { static_cast<void>(move_slide(list_.move_from(), list_.move_to())); }

void Presenter::notes_edited() {
  if (syncing_) return;
  UiGuard lock(this);
  const uint32_t index = view_.slide_index();
  if (index >= deck_.slide_count() || deck_.slide(index).notes.view().equals(notes_.text())) return;
  bool kept = false;
  {
    SlideEdit edit(deck_, index, presentation::EditKind::Notes);
    if (edit) {
      kept = edit.slide().notes.assign(notes_.text());
      if (!kept) [[unlikely]] edit.cancel();
    }
  }
  if (!kept) [[unlikely]] {
    say("There is not enough memory to keep these notes. Close something you do not need and try again.");
    return;
  }
  if (welcome_) {
    welcome_ = false;
    say(StringView());
  }
  update_menus();
}

void Presenter::failed() {
  switch (view_.last_failure()) {
    case DeckStatus::TooLarge: say("That would make the slide or its text larger than Presenter can hold."); break;
    case DeckStatus::InvalidData: say("That cannot be done to this shape."); break;
    default: say("There is not enough memory for that. Close something you do not need and try again."); break;
  }
}

// --- Slides -----------------------------------------------------------------------------------------------------------------------------

void Presenter::slides_changed(uint32_t select) {
  UiGuard lock(this);
  const uint32_t count = deck_.slide_count();
  if (count != 0 && select >= count) select = count - 1;
  view_.deck_changed();
  view_.show_slide(select);
  list_.deck_changed();
  list_.select(select);
  sync_notes();
  if (welcome_) {
    welcome_ = false;
    say(StringView());
  }
  moved();
}

void Presenter::go_to_slide(uint32_t index) {
  if (index >= deck_.slide_count()) return;
  deck_.break_typing();
  slides_changed(index);
}

bool Presenter::new_slide(SlideLayout layout) {
  if (showing_) return false;
  const uint32_t count = deck_.slide_count();
  const uint32_t at = count == 0 ? 0 : view_.slide_index() + 1 > count ? count : view_.slide_index() + 1;
  const DeckStatus status = deck_.insert_slide(at, layout);
  if (status != DeckStatus::Ok) {
    say(status == DeckStatus::TooLarge ? "A presentation cannot have more slides than this." : "There is not enough memory for a new slide.");
    return false;
  }
  slides_changed(at);
  return true;
}

bool Presenter::duplicate_slide() {
  if (showing_ || view_.slide_index() >= deck_.slide_count()) return false;
  const uint32_t index = view_.slide_index();
  const DeckStatus status = deck_.duplicate_slide(index);
  if (status != DeckStatus::Ok) {
    say(status == DeckStatus::TooLarge ? "A presentation cannot have more slides than this." : "There is not enough memory for a copy of the slide.");
    return false;
  }
  slides_changed(index + 1);
  return true;
}

// (Edit > Undo brings the slide back, so this does not ask first)
bool Presenter::delete_slide() {
  if (showing_ || deck_.slide_count() <= 1) return false;   // (the menu item is disabled for the only slide)
  const uint32_t index = view_.slide_index();
  if (deck_.remove_slide(index) != DeckStatus::Ok) {
    say("There is not enough memory to delete the slide in a way that can be undone.");
    return false;
  }
  slides_changed(index);
  say("Deleted the slide. Undo brings it back.");
  return true;
}

bool Presenter::move_slide(uint32_t from, uint32_t to) {
  const uint32_t count = deck_.slide_count();
  if (showing_ || from >= count || to >= count || from == to) return false;
  if (deck_.move_slide(from, to) != DeckStatus::Ok) {
    say("There is not enough memory to move the slide.");
    return false;
  }
  slides_changed(to);
  return true;
}

void Presenter::move_slide_up() {
  if (view_.slide_index() > 0) static_cast<void>(move_slide(view_.slide_index(), view_.slide_index() - 1));
}

void Presenter::move_slide_down() { static_cast<void>(move_slide(view_.slide_index(), view_.slide_index() + 1)); }

void Presenter::next_slide() {
  if (view_.slide_index() + 1 < deck_.slide_count()) go_to_slide(view_.slide_index() + 1);
}

void Presenter::previous_slide() {
  if (view_.slide_index() > 0) go_to_slide(view_.slide_index() - 1);
}

void Presenter::background_everywhere() {
  if (view_.slide_index() < deck_.slide_count()) view_.set_background(deck_.slide(view_.slide_index()).background, true);
}

void Presenter::set_transition(Transition transition) {
  view_.set_transition(transition, false);
  update_menus();
}

void Presenter::transition_everywhere() {
  if (view_.slide_index() < deck_.slide_count()) view_.set_transition(deck_.slide(view_.slide_index()).transition, true);
}

// --- Edit: to the control the keyboard is in ---------------------------------------------------------------------------------------------

// Notes are undone with everything else: a change to them is a step of the presentation's history like any other.
void Presenter::undo() { view_.undo(); }
void Presenter::redo() { view_.redo(); }

void Presenter::cut() {
  if (target() == Target::Notes) static_cast<void>(notes_.cut_selection());
  else if (target() == Target::Slide) static_cast<void>(view_.cut_selection());
}

void Presenter::copy() {
  if (target() == Target::Notes) static_cast<void>(notes_.copy_selection());
  else if (target() == Target::Slide) static_cast<void>(view_.copy_selection());
}

void Presenter::paste() {
  if (target() == Target::Notes) notes_.paste();
  else if (target() == Target::Slide) view_.paste();
}

void Presenter::erase() {
  switch (target()) {
    case Target::Notes: notes_.delete_selection(); break;
    case Target::List: static_cast<void>(delete_slide()); break;
    case Target::Slide: view_.delete_selection(); break;
  }
}

void Presenter::duplicate() {
  if (target() == Target::List) static_cast<void>(duplicate_slide());
  else if (target() == Target::Slide) static_cast<void>(view_.duplicate());
}

void Presenter::select_all() {
  if (target() == Target::Notes) notes_.select_all();
  else if (target() == Target::Slide) view_.select_all();
}

// --- Formatting -------------------------------------------------------------------------------------------------------------------------

void Presenter::tool_clicked(uint32_t index) {
  switch (tools_[index % kToolCount]->icon()) {
    case ToolGlyph::NewSlide: new_content_slide(); break;
    case ToolGlyph::TextBox: insert_text_box(); break;
    case ToolGlyph::Rectangle: insert_rectangle(); break;
    case ToolGlyph::Ellipse: insert_ellipse(); break;
    case ToolGlyph::Line: insert_line(); break;
    case ToolGlyph::Bold: bold(); break;
    case ToolGlyph::Italic: italic(); break;
    case ToolGlyph::Underline: underline(); break;
    case ToolGlyph::AlignLeft: align_left(); break;
    case ToolGlyph::AlignCenter: align_center(); break;
    case ToolGlyph::AlignRight: align_right(); break;
    case ToolGlyph::Bullets: bullets(); break;
    case ToolGlyph::Numbers: numbers(); break;
    case ToolGlyph::Play: show_from_start(); break;
    default: break;
  }
}

// From the menu, a shape of the usual size in the middle of the slide (which works from the keyboard alone). The tool bar's button
// does the same; picking it again while it is down is not needed, as nothing stays armed.
void Presenter::pick_tool(SlideTool tool) {
  static constexpr ShapeKind kKinds[] = {ShapeKind::TextBox, ShapeKind::TextBox, ShapeKind::Rectangle, ShapeKind::Ellipse, ShapeKind::Line};
  if (showing_ || tool == SlideTool::Select) return;
  focus_view();
  static_cast<void>(view_.insert_shape(kKinds[static_cast<uint32_t>(tool) % 5]));   // (the view reports a failure through on_failed)
}

void Presenter::toggle_flag(uint8_t flag) {
  view_.toggle(flag);
  focus_view();   // (typing goes on in the slide, not in the button)
}

void Presenter::align(Alignment alignment) {
  ParagraphStyle style;
  style.alignment = alignment;
  view_.set_paragraph_style(paragraph_mask::kAlignment, style);
  focus_view();
}

void Presenter::toggle_list(ListKind kind) {
  uint32_t same = 0;
  ParagraphStyle style = view_.paragraph_style(&same);
  style.list = (same & paragraph_mask::kList) && style.list == kind ? ListKind::None : kind;
  view_.set_paragraph_style(paragraph_mask::kList, style);
  focus_view();
}

void Presenter::set_family(wordprocessor::FontFamily family) {
  TextStyle style;
  style.family = family;
  view_.set_text_style(text_mask::kFamily, style);
  focus_view();
}

// Two points (four half points) up or down from the size at the caret, or at the start of the selection.
void Presenter::change_size(int32_t half_points) {
  TextStyle style = view_.text_style();
  const int32_t size = static_cast<int32_t>(style.size) + half_points;
  style.size = static_cast<uint16_t>(size < TextStyle::kMinSize ? TextStyle::kMinSize : size > TextStyle::kMaxSize ? TextStyle::kMaxSize : size);
  view_.set_text_style(text_mask::kSize, style);
  focus_view();
}

// The status bar says what the button under the pointer (or with the keyboard) does, as its picture alone does not.
void Presenter::tool_hint() {
  static constexpr StringView kShortcuts[kToolCount] = {"Ctrl+M", "", "", "", "", "Ctrl+B", "Ctrl+I", "Ctrl+U", "Ctrl+L", "Ctrl+E", "Ctrl+R", "", "", "F5"};
  UiGuard lock(this);
  for (uint32_t i = 0; i < kToolCount; ++i) {
    if (!tools_[i]->wants_hint()) continue;
    String text(allocator());
    if (kShortcuts[i].empty()) text.assign(tools_[i]->name());
    else format_message(&text, "%1 (%2)", tools_[i]->name(), kShortcuts[i]);
    say(text.view());
    hinting_ = true;
    return;
  }
  if (hinting_) say(StringView());
  hinting_ = false;
}

void Presenter::font_picked() {
  if (syncing_ || font_.selected_index() < 0) return;
  TextStyle style;
  style.family = static_cast<wordprocessor::FontFamily>(font_.selected_index() % 3);
  view_.set_text_style(text_mask::kFamily, style);
  focus_view();
}

void Presenter::size_picked() {
  const int32_t index = size_.selected_index();
  if (syncing_ || index < 0 || static_cast<uint32_t>(index) >= sizeof(kSizes) / sizeof(kSizes[0])) return;
  TextStyle style;
  style.size = static_cast<uint16_t>(kSizes[index] * 2);
  view_.set_text_style(text_mask::kSize, style);
  focus_view();
}

void Presenter::ask_color(ColorFor what) {
  static constexpr StringView kTitles[] = {"Text Color", "Fill Color", "Line Color", "Background Color"};
  if (!color_dialog_ || !manager() || showing_) return;   // (the menu items are disabled then)
  const Shape* shape = view_.selected();
  uint32_t initial = 0xFFFFFFFF;
  switch (what) {
    case ColorFor::Text: initial = view_.text_style().color; break;
    case ColorFor::Fill: initial = shape && (shape->fill >> 24) ? shape->fill : 0xFFFFFFFF; break;
    case ColorFor::Line: initial = shape && (shape->line >> 24) ? shape->line : 0xFF000000; break;
    case ColorFor::Background: initial = view_.slide_index() < deck_.slide_count() ? deck_.slide(view_.slide_index()).background : 0xFFFFFFFF; break;
  }
  color_for_ = what;
  if (!color_dialog_->show(*manager(), kTitles[static_cast<uint32_t>(what) % 4], initial, {&Presenter::on_color_picked, this}))
    say("The Color dialog is already open for another window.");
}

void Presenter::on_color_picked(void* self, Control&) {
  auto* w = static_cast<Presenter*>(self);
  if (!w->color_dialog_->accepted()) return;
  const uint32_t color = 0xFF000000u | w->color_dialog_->color();
  switch (w->color_for_) {
    case ColorFor::Text: {
      TextStyle style;
      style.color = color;
      w->view_.set_text_style(text_mask::kColor, style);
      break;
    }
    case ColorFor::Fill: w->view_.set_fill(color); break;
    case ColorFor::Line: w->view_.set_line(color); break;
    case ColorFor::Background: w->view_.set_background(color, false); break;
  }
  w->focus_view();
}

void Presenter::about() {
  show_about("Presenter makes the slides for a talk and shows them full screen. It opens and saves PowerPoint presentations. It is part of TheoryCraftOS.");
}

void Presenter::set_zoom(uint32_t percent) {
  view_.set_zoom(percent);
  update_status();
  update_menus();
}

void Presenter::zoom_in() {
  for (const uint32_t zoom : kZooms) {
    if (zoom <= view_.zoom()) continue;
    set_zoom(zoom);
    return;
  }
}

void Presenter::zoom_out() {
  uint32_t below = 0;
  for (const uint32_t zoom : kZooms)
    if (zoom < view_.zoom()) below = zoom;
  if (below != 0) set_zoom(below);
}

void Presenter::toggle_notes() {
  UiGuard lock(this);
  notes_shown_ = !notes_shown_;
  if (!notes_shown_ && notes_.focused()) focus_view();
  if (!showing_) {
    notes_panel_.set_visible(notes_shown_);
    layout();
  }
  update_menus();
}

// --- The slide show ---------------------------------------------------------------------------------------------------------------------

void Presenter::start_show(uint32_t index) {
  UiGuard lock(this);
  if (showing_ || deck_.slide_count() == 0) return;
  view_.end_text_edit();
  deck_.break_typing();
  showing_ = true;
  show_was_fullscreen_ = fullscreen();
  Control* const normal[] = {&menu_, &tool_bar_, &status_bar_, &list_, &notes_panel_, &view_};
  for (Control* control : normal) control->set_visible(false);
  show_.set_visible(true);
  set_padding(Insets::all(0));
  set_fullscreen(true);
  layout();
  show_.start(index < deck_.slide_count() ? index : 0);
  if (Window* w = window()) w->set_focus(&show_);
}

void Presenter::show_finished() {
  UiGuard lock(this);
  if (!showing_) return;
  showing_ = false;
  show_.set_visible(false);
  Control* const normal[] = {&menu_, &tool_bar_, &status_bar_, &list_, &view_};
  for (Control* control : normal) control->set_visible(true);
  notes_panel_.set_visible(notes_shown_);
  set_padding(Insets::all(4));
  if (!show_was_fullscreen_) set_fullscreen(false);
  layout();
  // The slide the show ended on is the one to go on working with.
  slides_changed(show_.slide_index());
  focus_view();
  say(StringView());
}

void Presenter::show_moved() {}

// --- Printing: a slide to a page --------------------------------------------------------------------------------------------------------

Presenter::Pages::~Pages() { release_view(owner_.allocator(), pixels_); }

uint32_t Presenter::Pages::page_count() { return owner_.deck_.slide_count(); }

graphics::Surface Presenter::Pages::page(uint32_t index) {
  const Deck& deck = owner_.deck_;
  if (index >= deck.slide_count()) [[unlikely]] return graphics::Surface();
  const uint32_t zoom = zoom_within(deck, kPrintSide, kPrintZoom);
  if (pixels_.empty()) pixels_ = allocate_view<uint32_t>(owner_.allocator(), slide_pixels(deck, zoom));
  const graphics::Surface surface = slide_surface(deck, zoom, pixels_);
  if (!surface.valid() || !owner_.print_painter_.render(surface, deck, deck.slide(index))) [[unlikely]] return graphics::Surface();
  return surface;
}

void Presenter::ask_print() {
  if (!can_print() || !manager() || showing_) return;   // (the menu item is disabled then)
  // The slide shown, small, for the dialog's preview.
  release_preview();
  if (view_.slide_index() < deck_.slide_count()) {
    const uint32_t zoom = zoom_within(deck_, kPreviewSide, 100);
    preview_pixels_ = allocate_view<uint32_t>(allocator(), slide_pixels(deck_, zoom));
    preview_ = slide_surface(deck_, zoom, preview_pixels_);
    if (preview_.valid() && !print_painter_.render(preview_, deck_, deck_.slide(view_.slide_index()))) preview_ = graphics::Surface();
  }
  print_dialog_->set_picture(preview_.valid() ? &preview_ : nullptr);
  if (!print_dialog_->show(*manager(), PrintDialog::Kind::Picture, "Print", {&Presenter::on_print_picked, this})) {
    release_preview();
    say("The Print dialog is already open for another window.");
  }
}

void Presenter::on_print_picked(void* self, Control&) {
  auto* w = static_cast<Presenter*>(self);
  PrintDialog& d = *w->print_dialog_;
  const bool go = d.accepted() && d.print_service();
  w->release_preview();
  if (!go) return;
  String error(w->allocator());
  Pages pages(*w);
  if (d.print_service()->print_pages(d.printer_index(), pages, w->document_name(), d.options(), &error)) {
    w->say("Sent to the printer: one slide to a page.");
  } else {
    w->notify(NoticeKind::Error, "\"%1\" could not be printed. %2", w->document_name(), error.view());
  }
}

// --- Files ------------------------------------------------------------------------------------------------------------------------------

void Presenter::carry_out(Next next, StringView path) {
  if (next == Next::New) start_new();
  else if (next == Next::Open) show_open_dialog();
  else if (next == Next::OpenFile) read_document(path);
}

void Presenter::start_new() {
  if (deck_.reset() != DeckStatus::Ok) say("There is not enough memory for a new presentation.");
  else say("New presentation.");
  name_new_document();
  slides_changed(0);
}

bool Presenter::new_presentation() {
  if (showing_ || !ready_for(Next::New)) return false;
  start_new();
  return true;
}

void Presenter::ask_open() {
  if (!can_open() || !manager() || showing_) return;   // (the menu item is disabled then)
  if (ready_for(Next::Open)) show_open_dialog();
}

void Presenter::show_open_dialog() {
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, ".pptx", false, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kFilters, 2, start.view(), {&Presenter::on_open_picked, this}))
    say("The Open dialog is already open for another window.");
}

void Presenter::ask_save_as() {
  if (!can_open() || !manager() || showing_) {
    save_abandoned();
    return;
  }
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, ".pptx", true, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save As", kFilters, 2, start.view(), {&Presenter::on_save_picked, this})) {
    save_abandoned();
    say("The Save As dialog is already open for another window.");
  }
}

void Presenter::ask_picture() {
  if (!can_open() || !manager() || showing_) return;   // (the menu item is disabled then)
  String start(allocator());
  if (!start.assign(filesystem::layout::kPictures) || !start.push_back('/')) [[unlikely]] start.clear();
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Insert Picture", kPictureFilters, 2, start.view(), {&Presenter::on_picture_picked, this}))
    say("The Open dialog is already open for another window.");
}

void Presenter::on_open_picked(void* self, Control&) {
  auto* w = static_cast<Presenter*>(self);
  if (w->dialog_->accepted()) w->read_document(w->dialog_->selected_path());   // (the unsaved changes were dealt with before the dialog opened)
}

void Presenter::on_save_picked(void* self, Control&) {
  auto* w = static_cast<Presenter*>(self);
  if (w->dialog_->accepted()) w->write_document(w->dialog_->selected_path());
  else w->save_abandoned();
}

void Presenter::on_picture_picked(void* self, Control&) {
  auto* w = static_cast<Presenter*>(self);
  if (w->dialog_->accepted()) static_cast<void>(w->insert_picture_file(w->dialog_->selected_path()));
}

void Presenter::on_drop(StringView text, int32_t, int32_t, const Control*) {
  // A presentation dropped on the window is opened; any other file is taken for a picture to put on the slide.
  if (is_presentation_name(text)) static_cast<void>(open_file(text));
  else static_cast<void>(insert_picture_file(text));
}

// All of a file of at most `limit` bytes. `*bytes` is the caller's to release (also on failure, when it may be empty).
bool Presenter::read_bytes(StringView path, ArrayView<uint8_t>* bytes, uint64_t* size, FileStatus* status) {
  *size = 0;
  UniquePointer<IFile> file;
  *status = fs_->open_file(path, OpenMode::Read, &file);
  if (*status != FileStatus::Ok) return false;
  const uint64_t length = file->size();
  if (length > kMaxFileBytes) {
    *status = FileStatus::Ok;   // (not a failure of the disk: the caller says it is too large)
    *size = length;
    return false;
  }
  *bytes = allocate_view<uint8_t>(allocator(), length ? length : 1);
  uint64_t got = 0;
  *status = bytes->empty() ? FileStatus::OutOfMemory : length ? file->read(0, bytes->first(length), &got) : FileStatus::Ok;
  if (*status != FileStatus::Ok) return false;
  *size = got;
  return true;
}

bool Presenter::insert_picture_file(StringView requested) {
  String path(allocator());
  if (showing_ || !fs_ || !normalize(requested, &path) || path.empty()) return false;
  const StringView name = name_of(path.view());
  ArrayView<uint8_t> bytes;
  uint64_t size = 0;
  FileStatus status = FileStatus::Ok;
  const bool read = read_bytes(path.view(), &bytes, &size, &status);
  SharedPointer<const presentation::Picture> picture;
  if (read && size <= presentation::kMaxPictureBytes) picture = presentation::load_picture(allocator(), ConstByteView(bytes.first(size)));
  release_view(allocator(), bytes);
  if (!read && status != FileStatus::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  if (!read || size > presentation::kMaxPictureBytes) {
    notify(NoticeKind::Error, "\"%1\" is too large to put on a slide: Presenter takes pictures of up to 32 MB.", name);
    return false;
  }
  if (!picture) {
    notify(NoticeKind::Error, "\"%1\" is not a picture Presenter can show, or there is not enough memory for it.", name);
    return false;
  }
  focus_view();
  if (!view_.insert_picture(picture)) return false;   // (the view said why, through on_failed)
  String message(allocator());
  format_message(&message, "Inserted \"%1\".", name);
  say(message.view());
  return true;
}

bool Presenter::open_file(StringView requested) {
  String path(allocator());
  if (showing_ || !normalize(requested, &path) || path.empty()) return false;
  if (!fs_) {
    say("There is no disk to open files from.");
    return false;
  }
  if (!ready_for(Next::OpenFile, path.view())) return false;
  return read_document(path.view());
}

bool Presenter::read_document(StringView path) {
  if (!fs_) return false;
  const StringView name = name_of(path);
  ArrayView<uint8_t> bytes;
  uint64_t size = 0;
  FileStatus status = FileStatus::Ok;
  if (!read_bytes(path, &bytes, &size, &status)) {
    release_view(allocator(), bytes);
    if (status != FileStatus::Ok) notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    else notify(NoticeKind::Error, "\"%1\" is too large for Presenter, which opens presentations of up to 256 MB. Open it with another program.", name);
    return false;
  }
  view_.end_text_edit();
  const ConstByteView data(bytes.first(size));
  const DeckStatus read = presentation::looks_like_pptx(data) ? presentation::read_pptx(data, &deck_) : DeckStatus::InvalidData;
  release_view(allocator(), bytes);
  if (read != DeckStatus::Ok) {
    // (a file that is not a presentation leaves the one that was open alone; any other failure left a new, empty one)
    if (read != DeckStatus::InvalidData || deck_.slide_count() == 0) {
      if (deck_.slide_count() == 0) static_cast<void>(deck_.reset());
      name_new_document();
    }
    slides_changed(read == DeckStatus::InvalidData ? view_.slide_index() : 0);
    if (read == DeckStatus::InvalidData) {
      notify(NoticeKind::Error, "\"%1\" is not a PowerPoint presentation (.pptx), or it is damaged. Presenter cannot open it.", name);
    } else if (read == DeckStatus::TooLarge) {
      notify(NoticeKind::Error, "\"%1\" has more slides, shapes or text than Presenter can hold. Open it with another program.", name);
    } else {
      notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(FileStatus::OutOfMemory, false));
    }
    return false;
  }
  name_document(path);
  slides_changed(0);
  focus_view();
  String message(allocator());
  format_message(&message, "Opened \"%1\".", name);
  say(message.view());
  return true;
}

bool Presenter::save_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested.empty() ? this->path() : requested, &path) || path.empty()) {
    ask_save_as();   // nowhere to save to yet: the same as Save As
    return false;
  }
  return write_document(path.view());
}

bool Presenter::write_document(StringView path) {
  if (!fs_) {
    save_abandoned();
    say("There is no disk to save files on.");
    return false;
  }
  ByteBuffer content(allocator());
  const DeckStatus made = presentation::write_pptx(deck_, &content);
  if (made != DeckStatus::Ok) {
    save_abandoned();
    if (made == DeckStatus::TooLarge) notify(NoticeKind::Error, "\"%1\" could not be saved: with its pictures it is larger than a presentation file can be (4 GB).", name_of(path));
    else notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(FileStatus::OutOfMemory, true));
    return false;
  }
  UniquePointer<IFile> file;
  FileStatus status = fs_->open_file(path, OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == FileStatus::Ok && content.size() != 0) status = file->write(0, content.view(), &written);
  if (status == FileStatus::Ok) status = file->flush();
  file.reset();
  if (status != FileStatus::Ok) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(status, true));
    return false;
  }
  fs_->flush();
  String saved(allocator());
  saved.assign(path);   // (`path` may be the frame's own path, which name_document() replaces)
  name_document(saved.view());
  deck_.mark_saved();
  update_menus();
  String message(allocator());
  format_message(&message, "Saved \"%1\".", document_name());
  say(message.view());
  document_saved();   // (what waited for the save - New, Open, closing - goes ahead)
  return true;
}

bool Presenter::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if (showing_) return Frame::on_key(args);   // (the show has its own keys, and the commands of the window do not apply to it)
  const bool shift = (args.modifiers & hardware::modifier::kShift) != 0;
  if (args.modifiers & hardware::modifier::kControl) {
    switch (args.usage) {
      case key::kA + 4: if (view_.has_text_target()) align_center(); return true;    // E
      case key::kA + 9: if (view_.has_text_target()) align_justify(); return true;   // J
      case key::kA + 11: if (view_.has_text_target()) align_left(); return true;     // L
      case key::kA + 12: new_content_slide(); return true;                           // M
      case key::kA + 13: new_presentation(); return true;                            // N
      case key::kA + 14: ask_open(); return true;                                    // O
      case key::kA + 15: ask_print(); return true;                                   // P
      case key::kA + 17: if (view_.has_text_target()) align_right(); return true;    // R
      case key::kA + 18:                                                             // S
        if (shift) ask_save_as();
        else if (can_save()) save_file();
        return true;
      case 0x27: zoom_fit(); return true;                                            // 0
      case 0x2E: zoom_in(); return true;                                             // =
      case 0x2D: zoom_out(); return true;                                            // -
      case 0x30: if (view_.has_text_target()) larger_text(); return true;            // ]
      case 0x2F: if (view_.has_text_target()) smaller_text(); return true;           // [
      default: break;
    }
    // The keys the slide answers itself when the keyboard is in it reach here from the list and the tool bar. (The notes keep their own.)
    if (!notes_.focused()) {
      switch (args.usage) {
        case key::kA + 1: if (view_.has_text_target()) bold(); return true;          // B
        case key::kA + 8: if (view_.has_text_target()) italic(); return true;        // I
        case key::kA + 20: if (view_.has_text_target()) underline(); return true;    // U
        case key::kA + 3: duplicate(); return true;                                  // D
        case key::kA + 24: redo(); return true;                                      // Y
        case key::kA + 25:                                                           // Z (with Shift: redo)
          if (shift) redo();
          else undo();
          return true;
        default: break;
      }
    }
  }
  if (args.usage == key::kF1 + 4) {   // F5 (with Shift: from the slide shown)
    start_show(shift ? view_.slide_index() : 0);
    return true;
  }
  if (args.usage == key::kF1 + 5) {   // F6: around the parts of the window (Tab is a character in a slide's text and in the notes)
    Control* const stops[] = {&list_, &view_, notes_shown_ ? static_cast<Control*>(&notes_) : nullptr,
                              font_.enabled() ? static_cast<Control*>(&font_) : static_cast<Control*>(&new_slide_)};   // (the tool bar is one stop)
    constexpr uint32_t kStops = sizeof(stops) / sizeof(stops[0]);
    const uint32_t at = list_.focused() ? 0 : view_.focused() ? 1 : notes_.focused() ? 2 : 3;
    Control* next = nullptr;
    for (uint32_t step = 1; step < kStops && !next; ++step) next = stops[shift ? (at + kStops - step) % kStops : (at + step) % kStops];
    if (Window* w = window(); w && next) w->set_focus(next);
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
