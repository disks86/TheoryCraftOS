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

#include "Desktop/WordProcessor.hpp"

#include "FileSystem/SystemLayout.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Proofing/ProofingService.hpp"
#include "Utility/AllocatedView.hpp"
#include "WordProcessor/Formats.hpp"

namespace desktop {

using namespace gui;
using filesystem::IFile;
using filesystem::OpenMode;
using wordprocessor::Alignment;
using wordprocessor::ListKind;
using wordprocessor::ParagraphStyle;
using wordprocessor::TextStyle;
namespace text_mask = wordprocessor::text_mask;
namespace paragraph_mask = wordprocessor::paragraph_mask;
using FileStatus = filesystem::Status;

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

using wordprocessor::FileFormat;

// The Open dialog's kinds of file, every document first; the Save As dialog's, one for each format a document is saved in (the first is
// what a new document is). FileDialog adds a kind's first extension to a name that has none. (FileDialog::kMaxFilters each.)
const FileDialog::Filter kOpenFilters[] = {
    {"All Documents", "docx;docm;dotx;dotm;doc;dot;odt;ott;fodt;wps;rtf;html;htm;xhtml;md;markdown;txt"},
    {"Word Documents", "docx;docm;dotx;dotm;doc;dot"},
    {"OpenDocument Text", "odt;ott;fodt"},
    {"Works Documents", "wps"},
    {"Rich Text Documents", "rtf"},
    {"Web Pages", "html;htm;xhtml"},
    {"Markdown", "md;markdown"},
    {"Text Documents", "txt"},
    {"All Files", "*"},
};
const FileDialog::Filter kSaveFilters[] = {
    {"Word Document", "docx"},
    {"Word 97-2003 Document", "doc"},
    {"OpenDocument Text", "odt"},
    {"Works Document", "wps"},
    {"Rich Text Document", "rtf"},
    {"Web Page", "html;htm"},
    {"Markdown", "md"},
    {"Text Document", "txt"},
    {"Word Template", "dotx"},
};
// File > Export as PDF's one kind of file.
const FileDialog::Filter kPdfFilters[] = {
    {"PDF Document", "pdf"},
};
static_assert(sizeof(kOpenFilters) / sizeof(kOpenFilters[0]) <= FileDialog::kMaxFilters);
static_assert(sizeof(kSaveFilters) / sizeof(kSaveFilters[0]) <= FileDialog::kMaxFilters);

// The families and sizes the format bar offers, in the order of wordprocessor::FontFamily and of the points.
constexpr StringView kFamilies[] = {"Sans Serif", "Serif", "Monospace"};
constexpr uint16_t kSizes[] = {8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48, 72};
constexpr uint32_t kZooms[] = {50, 75, 100, 125, 150, 200, 300};
constexpr uint16_t kSpaceAfter = 160;   // twips: 8 points

uint32_t g_documents = 0;   // numbers the new documents: "Document 1", "Document 2"...

}  // namespace

bool WordProcessor::is_document_name(StringView path) {
  FileFormat format;
  if (!wordprocessor::format_for_name(path, &format)) return false;
  return format != FileFormat::Html && format != FileFormat::Markdown && format != FileFormat::Text;
}

WordProcessor::WordProcessor(allocators::IAllocator& allocator)
    : DocumentFrame(allocator, "Word Processor", "Document", &g_documents),
      menu_(allocator),
      format_bar_(allocator),
      font_(allocator),
      size_(allocator),
      gap1_(allocator),
      gap2_(allocator),
      gap3_(allocator),
      gap4_(allocator),
      bold_(allocator, ToolGlyph::Bold),
      italic_(allocator, ToolGlyph::Italic),
      underline_(allocator, ToolGlyph::Underline),
      strike_(allocator, ToolGlyph::Strike),
      left_(allocator, ToolGlyph::AlignLeft),
      center_(allocator, ToolGlyph::AlignCenter),
      right_(allocator, ToolGlyph::AlignRight),
      justify_(allocator, ToolGlyph::Justify),
      bullets_(allocator, ToolGlyph::Bullets),
      numbers_(allocator, ToolGlyph::Numbers),
      outdent_(allocator, ToolGlyph::Outdent),
      indent_(allocator, ToolGlyph::Indent),
      tools_{&bold_, &italic_, &underline_, &strike_, &left_, &center_, &right_, &justify_, &bullets_, &numbers_, &outdent_, &indent_},
      status_bar_(allocator),
      status_(allocator),
      page_(allocator),
      words_(allocator),
      zoom_(allocator),
      find_bar_(allocator),
      find_label_(allocator),
      replace_label_(allocator),
      find_box_(allocator),
      replace_box_(allocator),
      find_next_(allocator),
      replace_(allocator),
      replace_all_(allocator),
      find_close_(allocator),
      match_case_(allocator),
      fonts_(allocator),
      view_(allocator, fonts_) {
  set_bounds({80, 40, 900, 620});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);

  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&call<&WordProcessor::update_menus>, this));
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New", {&call<&WordProcessor::new_now>, this}, "Ctrl+N");
    open_item_ = file->add_item("Open...", {&call<&WordProcessor::ask_open>, this}, "Ctrl+O");
    save_item_ = file->add_item("Save", {&call<&WordProcessor::save_now>, this}, "Ctrl+S");
    save_as_item_ = file->add_item("Save As...", {&call<&WordProcessor::ask_save_as>, this}, "Ctrl+Shift+S");
    export_item_ = file->add_item("Export as PDF...", {&call<&WordProcessor::ask_export_pdf>, this}, "Ctrl+Shift+E");
    file->add_separator();
    print_item_ = file->add_item("Print...", {&call<&WordProcessor::ask_print>, this}, "Ctrl+P");
    file->add_separator();
    file->add_item("Exit", {&call<&WordProcessor::exit_now>, this});   // (the document goes with its window, so this is Exit and not Close)
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    undo_item_ = edit->add_item("Undo", {&call<&WordProcessor::undo>, this}, "Ctrl+Z");
    redo_item_ = edit->add_item("Redo", {&call<&WordProcessor::redo>, this}, "Ctrl+Y");
    edit->add_separator();
    cut_item_ = edit->add_item("Cut", {&call<&WordProcessor::cut>, this}, "Ctrl+X");
    copy_item_ = edit->add_item("Copy", {&call<&WordProcessor::copy>, this}, "Ctrl+C");
    paste_item_ = edit->add_item("Paste", {&call<&WordProcessor::paste>, this}, "Ctrl+V");
    delete_item_ = edit->add_item("Delete", {&call<&WordProcessor::erase>, this}, "Del");
    edit->add_separator();
    edit->add_item("Select All", {&call<&WordProcessor::select_all>, this}, "Ctrl+A");
    edit->add_separator();
    edit->add_item("Find...", {&call<&WordProcessor::show_find_only>, this}, "Ctrl+F");
    find_next_item_ = edit->add_item("Find Next", {&call<&WordProcessor::find_forward>, this}, "F3");
    find_previous_item_ = edit->add_item("Find Previous", {&call<&WordProcessor::find_backward>, this}, "Shift+F3");
    edit->add_item("Replace...", {&call<&WordProcessor::show_replace>, this}, "Ctrl+H");
  }
  if (Menu* view = menu_.add_menu("View")) {
    zoom_in_item_ = view->add_item("Zoom In", {&call<&WordProcessor::zoom_in>, this}, "Ctrl+=");
    zoom_out_item_ = view->add_item("Zoom Out", {&call<&WordProcessor::zoom_out>, this}, "Ctrl+-");
    view->add_item("Actual Size", {&call<&WordProcessor::zoom_actual>, this}, "Ctrl+0");
  }
  if (Menu* insert = menu_.add_menu("Insert")) insert->add_item("Page Break", {&call<&WordProcessor::page_break>, this}, "Ctrl+Enter");
  if (Menu* format = menu_.add_menu("Format")) {
    bold_item_ = format->add_item("Bold", {&call<&WordProcessor::bold>, this}, "Ctrl+B");
    italic_item_ = format->add_item("Italic", {&call<&WordProcessor::italic>, this}, "Ctrl+I");
    underline_item_ = format->add_item("Underline", {&call<&WordProcessor::underline>, this}, "Ctrl+U");
    strike_item_ = format->add_item("Strikethrough", {&call<&WordProcessor::strike>, this});
    color_item_ = format->add_item("Text Color...", {&call<&WordProcessor::ask_color>, this});
    format->add_separator();
    sans_item_ = format->add_item("Sans Serif Font", {&call<&WordProcessor::sans_font>, this});
    serif_item_ = format->add_item("Serif Font", {&call<&WordProcessor::serif_font>, this});
    mono_item_ = format->add_item("Monospace Font", {&call<&WordProcessor::mono_font>, this});
    larger_item_ = format->add_item("Larger Text", {&call<&WordProcessor::larger_text>, this}, "Ctrl+]");
    smaller_item_ = format->add_item("Smaller Text", {&call<&WordProcessor::smaller_text>, this}, "Ctrl+[");
  }
  if (Menu* format = menu_.add_menu("Paragraph")) {
    left_item_ = format->add_item("Align Left", {&call<&WordProcessor::align_left>, this}, "Ctrl+L");
    center_item_ = format->add_item("Center", {&call<&WordProcessor::align_center>, this}, "Ctrl+E");
    right_item_ = format->add_item("Align Right", {&call<&WordProcessor::align_right>, this}, "Ctrl+R");
    justify_item_ = format->add_item("Justify", {&call<&WordProcessor::align_justify>, this}, "Ctrl+J");
    format->add_separator();
    bullets_item_ = format->add_item("Bulleted List", {&call<&WordProcessor::bullets>, this});
    numbers_item_ = format->add_item("Numbered List", {&call<&WordProcessor::numbers>, this});
    format->add_item("Increase Indent", {&call<&WordProcessor::indent>, this});
    outdent_item_ = format->add_item("Decrease Indent", {&call<&WordProcessor::outdent>, this});
    format->add_separator();
    single_item_ = format->add_item("Single Line Spacing", {&call<&WordProcessor::single_spacing>, this}, "Ctrl+1");
    wide_item_ = format->add_item("1.5 Line Spacing", {&call<&WordProcessor::wide_spacing>, this}, "Ctrl+5");
    double_item_ = format->add_item("Double Line Spacing", {&call<&WordProcessor::double_spacing>, this}, "Ctrl+2");
    space_after_item_ = format->add_item("Space After Paragraph", {&call<&WordProcessor::toggle_space_after>, this});
  }
  if (Menu* tools = menu_.add_menu("Tools")) {
    spelling_item_ = tools->add_item("Check Spelling", {&call<&WordProcessor::toggle_spelling>, this});
    grammar_item_ = tools->add_item("Check Grammar", {&call<&WordProcessor::toggle_grammar>, this});
    tools->add_separator();
    tools->add_item("Word Count", {&call<&WordProcessor::word_count>, this});
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Word Processor", {&call<&WordProcessor::about>, this});

  // The format bar: the font and its size, then the buttons in groups.
  format_bar_.set_dock(DockStyle::Top);
  format_bar_.set_size(0, 30);
  format_bar_.set_padding(Insets::all(3));
  for (const StringView& family : kFamilies) font_.add_item(family);
  String number(allocator);
  for (const uint16_t points : kSizes) {
    number.clear();
    number.append_uint(points);
    size_.add_item(number.view());
  }
  // (these two run where they are fired: the boxes are also set from the document, which must not come back as a command)
  font_.on_selection_changed(Handler::immediate(&call<&WordProcessor::font_picked>, this));
  size_.on_selection_changed(Handler::immediate(&call<&WordProcessor::size_picked>, this));
  auto place = [&](Control& control, int32_t width) {
    control.set_dock(DockStyle::Left);
    control.set_size(width, 0);
    format_bar_.add(&control);
  };
  place(font_, 120);
  place(size_, 56);
  place(gap1_, 8);
  static constexpr void (*kToolHandlers[kToolCount])(void*, Control&) = {
      &on_tool<ToolGlyph::Bold>,      &on_tool<ToolGlyph::Italic>,     &on_tool<ToolGlyph::Underline>, &on_tool<ToolGlyph::Strike>,
      &on_tool<ToolGlyph::AlignLeft>, &on_tool<ToolGlyph::AlignCenter>, &on_tool<ToolGlyph::AlignRight>, &on_tool<ToolGlyph::Justify>,
      &on_tool<ToolGlyph::Bullets>,   &on_tool<ToolGlyph::Numbers>,    &on_tool<ToolGlyph::Outdent>,   &on_tool<ToolGlyph::Indent>};
  for (uint32_t i = 0; i < kToolCount; ++i) {
    tools_[i]->on_click({kToolHandlers[i], this});
    tools_[i]->on_hint_changed(Handler::immediate(&call<&WordProcessor::tool_hint>, this));
    place(*tools_[i], ToolButton::kSize);
    if (i == 3) place(gap2_, 8);
    if (i == 7) place(gap3_, 8);
    if (i == 9) place(gap4_, 8);
  }

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  zoom_.set_dock(DockStyle::Right);
  zoom_.set_size(56, 0);
  words_.set_dock(DockStyle::Right);
  words_.set_size(110, 0);
  page_.set_dock(DockStyle::Right);
  page_.set_size(120, 0);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&zoom_);
  status_bar_.add(&words_);
  status_bar_.add(&page_);
  status_bar_.add(&status_);

  // The find bar: hidden until Edit > Find or Replace.
  find_bar_.set_dock(DockStyle::Bottom);
  find_bar_.set_size(0, 30);
  find_bar_.set_padding(Insets::all(3));
  find_label_.set_text("Find:");
  replace_label_.set_text("Replace with:");
  find_next_.set_text("Find Next");
  replace_.set_text("Replace");
  replace_all_.set_text("Replace All");
  find_close_.set_text("Close");
  match_case_.set_text("Match case");
  find_box_.set_max_length(256);
  replace_box_.set_max_length(256);
  find_box_.on_changed(Handler::immediate(&call<&WordProcessor::find_text_changed>, this));
  find_next_.on_click({&call<&WordProcessor::find_forward>, this});
  replace_.on_click({&call<&WordProcessor::replace_one>, this});
  replace_all_.on_click({&call<&WordProcessor::replace_everything>, this});
  find_close_.on_click({&call<&WordProcessor::hide_find>, this});
  auto in_find_bar = [&](Control& control, int32_t width, DockStyle dock = DockStyle::Left) {
    control.set_dock(dock);
    control.set_size(width, 0);
    find_bar_.add(&control);
  };
  in_find_bar(find_close_, 64, DockStyle::Right);
  in_find_bar(find_label_, 48);
  in_find_bar(find_box_, 140);
  in_find_bar(replace_label_, 112);
  in_find_bar(replace_box_, 140);
  in_find_bar(find_next_, 88);
  in_find_bar(replace_, 80);
  in_find_bar(replace_all_, 104);
  in_find_bar(match_case_, 110);
  find_bar_.set_visible(false);

  view_.set_dock(DockStyle::Fill);
  view_.on_changed(Handler::immediate(&call<&WordProcessor::edited>, this));
  view_.on_caret_moved(Handler::immediate(&call<&WordProcessor::moved>, this));
  view_.on_failed(Handler::immediate(&call<&WordProcessor::failed>, this));

  add(&menu_);
  add(&format_bar_);
  add(&status_bar_);
  add(&find_bar_);
  add(&view_);  // Fill goes last
  update_find_buttons();
  moved();
  say("Start typing, or choose Open from the File menu.");
  welcome_ = true;
}

WordProcessor::~WordProcessor() { release_preview(); }

void WordProcessor::release_preview() {
  if (print_dialog_ && preview_.valid()) print_dialog_->set_picture(nullptr);
  release_view(allocator(), preview_pixels_);
  preview_pixels_ = ArrayView<uint32_t>();
  preview_ = graphics::Surface();
}

void WordProcessor::focus_view() {
  if (Window* w = window()) w->set_focus(&view_);
}

// --- What the menus, the format bar and the status bar show ---------------------------------------------------------------------------

// The items that cannot work right now are disabled (and say so by being grey) instead of answering with a message; the ones that are a
// state of the text are ticked.
void WordProcessor::update_menus() {
  UiGuard lock(this);
  const bool selected = view_.has_selection();
  if (open_item_) open_item_->set_enabled(can_open());
  if (save_item_) save_item_->set_enabled(can_save());
  if (save_as_item_) save_as_item_->set_enabled(can_open());
  if (export_item_) export_item_->set_enabled(can_open());   // (as Save As: it needs the dialog and a disk)
  if (print_item_) print_item_->set_enabled(can_print());
  if (undo_item_) undo_item_->set_enabled(view_.can_undo());
  if (redo_item_) redo_item_->set_enabled(view_.can_redo());
  if (cut_item_) cut_item_->set_enabled(selected);
  if (copy_item_) copy_item_->set_enabled(selected);
  if (paste_item_) paste_item_->set_enabled(view_.can_paste());
  if (delete_item_) delete_item_->set_enabled(selected);
  const bool findable = !find_box_.text().empty();
  if (find_next_item_) find_next_item_->set_enabled(findable);
  if (find_previous_item_) find_previous_item_->set_enabled(findable);
  uint32_t same = 0;
  const TextStyle style = view_.text_style(&same);
  if (bold_item_) bold_item_->set_checked((same & text_mask::kBold) && style.bold());
  if (italic_item_) italic_item_->set_checked((same & text_mask::kItalic) && style.italic());
  if (underline_item_) underline_item_->set_checked((same & text_mask::kUnderline) && style.underline());
  if (strike_item_) strike_item_->set_checked((same & text_mask::kStrike) && style.strike());
  if (color_item_) color_item_->set_enabled(color_dialog_ != nullptr);
  const bool one_family = (same & text_mask::kFamily) != 0;
  if (sans_item_) sans_item_->set_checked(one_family && style.family == wordprocessor::FontFamily::Sans);
  if (serif_item_) serif_item_->set_checked(one_family && style.family == wordprocessor::FontFamily::Serif);
  if (mono_item_) mono_item_->set_checked(one_family && style.family == wordprocessor::FontFamily::Mono);
  if (larger_item_) larger_item_->set_enabled(style.size < TextStyle::kMaxSize);
  if (smaller_item_) smaller_item_->set_enabled(style.size > TextStyle::kMinSize);
  uint32_t paragraph_same = 0;
  const ParagraphStyle paragraph = view_.paragraph_style(&paragraph_same);
  const bool aligned = (paragraph_same & paragraph_mask::kAlignment) != 0, listed = (paragraph_same & paragraph_mask::kList) != 0;
  const bool spaced = (paragraph_same & paragraph_mask::kLineSpacing) != 0;
  if (left_item_) left_item_->set_checked(aligned && paragraph.alignment == Alignment::Left);
  if (center_item_) center_item_->set_checked(aligned && paragraph.alignment == Alignment::Center);
  if (right_item_) right_item_->set_checked(aligned && paragraph.alignment == Alignment::Right);
  if (justify_item_) justify_item_->set_checked(aligned && paragraph.alignment == Alignment::Justify);
  if (bullets_item_) bullets_item_->set_checked(listed && paragraph.list == ListKind::Bullet);
  if (numbers_item_) numbers_item_->set_checked(listed && paragraph.list == ListKind::Number);
  if (outdent_item_) outdent_item_->set_enabled(paragraph.left_indent != 0 || !(paragraph_same & paragraph_mask::kLeftIndent));
  if (single_item_) single_item_->set_checked(spaced && paragraph.line_spacing == 100);
  if (wide_item_) wide_item_->set_checked(spaced && paragraph.line_spacing == 150);
  if (double_item_) double_item_->set_checked(spaced && paragraph.line_spacing == 200);
  if (space_after_item_) space_after_item_->set_checked((paragraph_same & paragraph_mask::kSpaceAfter) && paragraph.space_after != 0);
  // (without the system's proofing service there is nothing to check with)
  proofing::ProofingService* service = proofing::service();
  const bool can_check = service && service->default_proofreader();
  if (spelling_item_) {
    spelling_item_->set_enabled(can_check);
    spelling_item_->set_checked(can_check && view_.checks_spelling());
  }
  if (grammar_item_) {
    grammar_item_->set_enabled(can_check);
    grammar_item_->set_checked(can_check && view_.checks_grammar());
  }
  if (zoom_in_item_) zoom_in_item_->set_enabled(view_.zoom() < kZooms[sizeof(kZooms) / sizeof(kZooms[0]) - 1]);
  if (zoom_out_item_) zoom_out_item_->set_enabled(view_.zoom() > kZooms[0]);
}

void WordProcessor::update_format_bar() {
  uint32_t same = 0;
  const TextStyle style = view_.text_style(&same);
  uint32_t paragraph_same = 0;
  const ParagraphStyle paragraph = view_.paragraph_style(&paragraph_same);
  const bool aligned = (paragraph_same & paragraph_mask::kAlignment) != 0, listed = (paragraph_same & paragraph_mask::kList) != 0;
  bold_.set_checked((same & text_mask::kBold) && style.bold());
  italic_.set_checked((same & text_mask::kItalic) && style.italic());
  underline_.set_checked((same & text_mask::kUnderline) && style.underline());
  strike_.set_checked((same & text_mask::kStrike) && style.strike());
  left_.set_checked(aligned && paragraph.alignment == Alignment::Left);
  center_.set_checked(aligned && paragraph.alignment == Alignment::Center);
  right_.set_checked(aligned && paragraph.alignment == Alignment::Right);
  justify_.set_checked(aligned && paragraph.alignment == Alignment::Justify);
  bullets_.set_checked(listed && paragraph.list == ListKind::Bullet);
  numbers_.set_checked(listed && paragraph.list == ListKind::Number);
  outdent_.set_enabled(paragraph.left_indent != 0 || !(paragraph_same & paragraph_mask::kLeftIndent));
  // The boxes show the font and the size when all of the selection has one (and nothing when it is mixed, or a size the list lacks).
  int32_t size_index = -1;
  for (uint32_t i = 0; i < sizeof(kSizes) / sizeof(kSizes[0]); ++i)
    if ((same & text_mask::kSize) && style.size == kSizes[i] * 2) size_index = static_cast<int32_t>(i);
  syncing_ = true;
  font_.set_selected_index((same & text_mask::kFamily) ? static_cast<int32_t>(static_cast<uint32_t>(style.family) % 3) : -1);
  size_.set_selected_index(size_index);
  syncing_ = false;
}

void WordProcessor::update_status() {
  String text(allocator()), first(allocator()), second(allocator());
  first.append_uint(view_.caret_page() + 1);
  second.append_uint(view_.page_count() ? view_.page_count() : 1);
  format_message(&text, "Page %1 of %2", first.view(), second.view());
  if (!text.view().equals(page_.text())) page_.set_text(text.view());
  text.clear();
  text.append_uint(view_.zoom());
  text.push_back('%');
  if (!text.view().equals(zoom_.text())) zoom_.set_text(text.view());
}

void WordProcessor::edited() {
  UiGuard lock(this);
  if (welcome_) {   // (the invitation to start typing has been taken up)
    welcome_ = false;
    say(StringView());
  }
  // (the words of a long document are counted when asked for, not at every key)
  String text(allocator());
  if (view_.document().byte_count() <= kCountedBytes) {
    uint64_t words = 0, characters = 0;
    view_.document().count(&words, &characters);
    String number(allocator());
    number.append_uint(words);
    format_message(&text, words == 1 ? "%1 word" : "%1 words", number.view());
  }
  if (!text.view().equals(words_.text())) words_.set_text(text.view());
}

void WordProcessor::moved() {
  UiGuard lock(this);
  update_format_bar();
  update_status();
  update_menus();
}

void WordProcessor::failed() {
  using wordprocessor::Status;
  switch (view_.last_failure()) {
    case Status::TooLarge: say("That would make the document or the paragraph larger than Word Processor can hold."); break;
    case Status::InvalidData: say("The text to replace with cannot have line breaks."); break;
    default: say("There is not enough memory for that. Close something you do not need and try again."); break;
  }
}

// --- Formatting -------------------------------------------------------------------------------------------------------------------------

void WordProcessor::tool_clicked(ToolGlyph icon) {
  switch (icon) {
    case ToolGlyph::Bold: bold(); break;
    case ToolGlyph::Italic: italic(); break;
    case ToolGlyph::Underline: underline(); break;
    case ToolGlyph::Strike: strike(); break;
    case ToolGlyph::AlignLeft: align_left(); break;
    case ToolGlyph::AlignCenter: align_center(); break;
    case ToolGlyph::AlignRight: align_right(); break;
    case ToolGlyph::Justify: align_justify(); break;
    case ToolGlyph::Bullets: bullets(); break;
    case ToolGlyph::Numbers: numbers(); break;
    case ToolGlyph::Outdent: outdent(); break;
    case ToolGlyph::Indent: indent(); break;
    default: break;   // (the glyphs of other applications' tool bars)
  }
}

void WordProcessor::toggle_flag(uint8_t flag) {
  view_.toggle(flag);
  focus_view();   // (typing goes on in the document, not in the button)
}

void WordProcessor::align(Alignment alignment) {
  ParagraphStyle style;
  style.alignment = alignment;
  view_.set_paragraph_style(paragraph_mask::kAlignment, style);
  focus_view();
}

void WordProcessor::toggle_list(ListKind kind) {
  uint32_t same = 0;
  ParagraphStyle style = view_.paragraph_style(&same);
  style.list = (same & paragraph_mask::kList) && style.list == kind ? ListKind::None : kind;
  view_.set_paragraph_style(paragraph_mask::kList, style);
  focus_view();
}

void WordProcessor::set_line_spacing(uint16_t percent) {
  ParagraphStyle style;
  style.line_spacing = percent;
  view_.set_paragraph_style(paragraph_mask::kLineSpacing, style);
  focus_view();
}

void WordProcessor::toggle_space_after() {
  uint32_t same = 0;
  ParagraphStyle style = view_.paragraph_style(&same);
  style.space_after = (same & paragraph_mask::kSpaceAfter) && style.space_after != 0 ? 0 : kSpaceAfter;
  view_.set_paragraph_style(paragraph_mask::kSpaceAfter, style);
  focus_view();
}

void WordProcessor::set_family(wordprocessor::FontFamily family) {
  TextStyle style;
  style.family = family;
  view_.set_text_style(text_mask::kFamily, style);
  focus_view();
}

// A point (two half points) up or down from the size at the caret, or at the start of the selection.
void WordProcessor::change_size(int32_t half_points) {
  TextStyle style = view_.text_style();
  const int32_t size = static_cast<int32_t>(style.size) + half_points;
  style.size = static_cast<uint16_t>(size < TextStyle::kMinSize ? TextStyle::kMinSize : size > TextStyle::kMaxSize ? TextStyle::kMaxSize : size);
  view_.set_text_style(text_mask::kSize, style);
  focus_view();
}

// The status bar says what the button under the pointer (or with the keyboard) does, as its picture alone does not.
void WordProcessor::tool_hint() {
  static constexpr StringView kShortcuts[kToolCount] = {"Ctrl+B", "Ctrl+I", "Ctrl+U", "", "Ctrl+L", "Ctrl+E", "Ctrl+R", "Ctrl+J", "", "", "", ""};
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

void WordProcessor::font_picked() {
  if (syncing_ || font_.selected_index() < 0) return;
  TextStyle style;
  style.family = static_cast<wordprocessor::FontFamily>(font_.selected_index() % 3);
  view_.set_text_style(text_mask::kFamily, style);
  focus_view();
}

void WordProcessor::size_picked() {
  const int32_t index = size_.selected_index();
  if (syncing_ || index < 0 || static_cast<uint32_t>(index) >= sizeof(kSizes) / sizeof(kSizes[0])) return;
  TextStyle style;
  style.size = static_cast<uint16_t>(kSizes[index] * 2);
  view_.set_text_style(text_mask::kSize, style);
  focus_view();
}

void WordProcessor::ask_color() {
  if (!color_dialog_ || !manager()) return;   // (the menu item is disabled then)
  if (!color_dialog_->show(*manager(), "Text Color", view_.text_style().color, {&WordProcessor::on_color_picked, this}))
    say("The Color dialog is already open for another window.");
}

void WordProcessor::on_color_picked(void* self, Control&) {
  auto* w = static_cast<WordProcessor*>(self);
  if (!w->color_dialog_->accepted()) return;
  TextStyle style;
  style.color = 0xFF000000u | w->color_dialog_->color();
  w->view_.set_text_style(text_mask::kColor, style);
  w->focus_view();
}

void WordProcessor::toggle_spelling() { view_.set_proofing(!view_.checks_spelling(), view_.checks_grammar()); }
void WordProcessor::toggle_grammar() { view_.set_proofing(view_.checks_spelling(), !view_.checks_grammar()); }

void WordProcessor::word_count() {
  uint64_t words = 0, characters = 0;
  uint32_t paragraphs = 0, pages = 0;
  {
    UiGuard lock(this);
    view_.document().count(&words, &characters);
    paragraphs = view_.document().paragraph_count();
    pages = view_.page_count() ? view_.page_count() : 1;
  }
  String message(allocator()), rest(allocator()), first(allocator()), second(allocator());
  first.append_uint(words);
  second.append_uint(characters);
  String third(allocator());
  third.append_uint(paragraphs);
  format_message(&message, "Words: %1. Characters: %2. Paragraphs: %3. ", first.view(), second.view(), third.view());
  first.clear();
  first.append_uint(pages);
  format_message(&rest, "Pages: %1.", first.view());
  message.append(rest.view());
  notify(NoticeKind::Information, message.view());
}

void WordProcessor::about() {
  show_about("Word Processor writes letters, reports and other formatted documents, and checks their spelling and grammar. It is part of TheoryCraftOS.");
}

void WordProcessor::set_zoom(uint32_t percent) {
  view_.set_zoom(percent);
  update_status();
}

void WordProcessor::zoom_in() {
  for (const uint32_t zoom : kZooms) {
    if (zoom <= view_.zoom()) continue;
    set_zoom(zoom);
    return;
  }
}

void WordProcessor::zoom_out() {
  uint32_t below = 0;
  for (const uint32_t zoom : kZooms)
    if (zoom < view_.zoom()) below = zoom;
  if (below != 0) set_zoom(below);
}

// --- Finding ----------------------------------------------------------------------------------------------------------------------------

void WordProcessor::update_find_buttons() {
  const bool findable = !find_box_.text().empty();
  if (find_next_.enabled() != findable) find_next_.set_enabled(findable);
  if (replace_.enabled() != findable) replace_.set_enabled(findable);
  if (replace_all_.enabled() != findable) replace_all_.set_enabled(findable);
}

void WordProcessor::find_text_changed() { update_find_buttons(); }

void WordProcessor::show_find(bool replace) {
  UiGuard lock(this);
  if (!find_bar_.visible()) {
    find_bar_.set_visible(true);
    layout();
  }
  // What is selected (one line of it) is what is looked for.
  if (view_.has_selection()) {
    const wordprocessor::Range selected = view_.selection();
    String text(allocator());
    if (selected.start.paragraph == selected.end.paragraph && selected.end.offset - selected.start.offset <= 256 && view_.document().text_of(selected, &text))
      find_box_.set_text(text.view());
  }
  update_find_buttons();
  if (Window* w = window()) w->set_focus(replace && !find_box_.text().empty() ? &replace_box_ : &find_box_);
  (replace && !find_box_.text().empty() ? replace_box_ : find_box_).select_all();
}

void WordProcessor::hide_find() {
  UiGuard lock(this);
  if (find_bar_.visible()) {
    find_bar_.set_visible(false);
    layout();
  }
  focus_view();
}

bool WordProcessor::find_next(bool forward) {
  const StringView needle = find_box_.text();
  if (needle.empty()) {
    show_find(false);
    return false;
  }
  String message(allocator());
  if (!view_.find(needle, forward, match_case_.checked())) {
    format_message(&message, "\"%1\" was not found.", needle);
    say(message.view());
    return false;
  }
  say(StringView());
  return true;
}

void WordProcessor::replace_one() {
  const StringView needle = find_box_.text();
  if (needle.empty()) return;   // (the button is disabled then)
  const bool replaced = view_.replace_selected(needle, replace_box_.text(), match_case_.checked());
  String message(allocator());
  if (!replaced && !view_.has_selection()) {
    format_message(&message, "\"%1\" was not found.", needle);
    say(message.view());
  } else {
    say(replaced ? StringView("Replaced one occurrence.") : StringView());
  }
}

void WordProcessor::replace_everything() {
  const StringView needle = find_box_.text();
  if (needle.empty()) return;
  const uint32_t count = view_.replace_all(needle, replace_box_.text(), match_case_.checked());
  String message(allocator()), number(allocator());
  number.append_uint(count);
  if (count == 0) format_message(&message, "\"%1\" was not found.", needle);
  else format_message(&message, count == 1 ? "Replaced %1 occurrence. Undo puts it back." : "Replaced %1 occurrences. Undo puts them back.", number.view());
  say(message.view());
}

// --- Printing ---------------------------------------------------------------------------------------------------------------------------

WordProcessor::Pages::~Pages() { release_view(owner_.allocator(), pixels_); }

uint32_t WordProcessor::Pages::page_count() {
  // (the pages as they break at the size they are printed in: the same as on screen but for rounding)
  if (pixels_.empty()) {
    const DocumentView::PageSize size = owner_.view_.page_size(kPrintZoom);
    pixels_ = allocate_view<uint32_t>(owner_.allocator(), uint64_t{size.width} * size.height);
  }
  return owner_.view_.page_count();
}

graphics::Surface WordProcessor::Pages::page(uint32_t index) {
  const DocumentView::PageSize size = owner_.view_.page_size(kPrintZoom);
  if (pixels_.empty()) pixels_ = allocate_view<uint32_t>(owner_.allocator(), uint64_t{size.width} * size.height);
  graphics::Surface surface;
  if (pixels_.empty()) [[unlikely]] return surface;
  surface.pixels = pixels_;
  surface.width = surface.pitch = size.width;
  surface.height = size.height;
  graphics::SoftwareRenderer2D renderer(surface);
  if (!owner_.view_.render_page(renderer, index, kPrintZoom)) [[unlikely]] return graphics::Surface();
  return surface;
}

void WordProcessor::ask_print() {
  if (!can_print() || !manager()) return;   // (the menu item is disabled then)
  // The first page, small, for the dialog's preview.
  release_preview();
  const DocumentView::PageSize size = view_.page_size(kPreviewZoom);
  preview_pixels_ = allocate_view<uint32_t>(allocator(), uint64_t{size.width} * size.height);
  if (!preview_pixels_.empty()) {
    preview_.pixels = preview_pixels_;
    preview_.width = preview_.pitch = size.width;
    preview_.height = size.height;
    graphics::SoftwareRenderer2D renderer(preview_);
    if (!view_.render_page(renderer, 0, kPreviewZoom)) preview_ = graphics::Surface();
  }
  print_dialog_->set_picture(preview_.valid() ? &preview_ : nullptr);
  if (!print_dialog_->show(*manager(), PrintDialog::Kind::Picture, "Print", {&WordProcessor::on_print_picked, this})) {
    release_preview();
    say("The Print dialog is already open for another window.");
  }
}

void WordProcessor::on_print_picked(void* self, Control&) {
  auto* w = static_cast<WordProcessor*>(self);
  PrintDialog& d = *w->print_dialog_;
  const bool go = d.accepted() && d.print_service();
  w->release_preview();
  if (!go) return;
  String error(w->allocator());
  Pages pages(*w);
  if (d.print_service()->print_pages(d.printer_index(), pages, w->document_name(), d.options(), &error)) {
    w->say("Sent to the printer.");
  } else {
    w->notify(NoticeKind::Error, "\"%1\" could not be printed. %2", w->document_name(), error.view());
  }
}

// --- Files ------------------------------------------------------------------------------------------------------------------------------

void WordProcessor::carry_out(Next next, StringView path) {
  if (next == Next::New) start_new();
  else if (next == Next::Open) show_open_dialog();
  else if (next == Next::OpenFile) read_document(path);
}

void WordProcessor::start_new() {
  format_ = FileFormat::Docx;
  if (view_.new_document() != wordprocessor::Status::Ok) say("There is not enough memory for a new document.");
  else say("New document.");
  name_new_document();
  edited();
  moved();
}

bool WordProcessor::new_document() {
  if (!ready_for(Next::New)) return false;
  start_new();
  return true;
}

void WordProcessor::ask_open() {
  if (!can_open() || !manager()) return;   // (the menu item is disabled then)
  if (ready_for(Next::Open)) show_open_dialog();
}

void WordProcessor::show_open_dialog() {
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, "", false, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kOpenFilters, sizeof(kOpenFilters) / sizeof(kOpenFilters[0]), start.view(), {&WordProcessor::on_open_picked, this}))
    say("The Open dialog is already open for another window.");
}

void WordProcessor::ask_save_as() {
  if (!can_open() || !manager()) {
    save_abandoned();
    return;
  }
  String start(allocator());
  // (a new document's name gets the extension of the format it is in, which picks that kind in the dialog)
  String extension(allocator());
  if (!extension.push_back('.') || !extension.append(wordprocessor::format_info(format_).extension)) [[unlikely]] extension.clear();
  dialog_start(fs_, filesystem::layout::kDocuments, "", true, &start);
  if (path().empty() && !start.append(extension.view())) [[unlikely]] start.clear();
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save As", kSaveFilters, sizeof(kSaveFilters) / sizeof(kSaveFilters[0]), start.view(), {&WordProcessor::on_save_picked, this})) {
    save_abandoned();
    say("The Save As dialog is already open for another window.");
  }
}

void WordProcessor::ask_export_pdf() {
  if (!can_open() || !manager()) return;   // (the menu item is disabled then)
  // The dialog starts where the document is, with its name and ".pdf" (a new document: in the documents folder).
  String start(allocator());
  bool ok = dialog_start(fs_, filesystem::layout::kDocuments, ".pdf", true, &start);
  if (ok && !path().empty()) {
    const uint64_t slash = start.view().rfind('/');
    const uint64_t dot = start.view().rfind('.');
    if (dot != StringView::npos && (slash == StringView::npos || dot > slash + 1)) start.truncate(dot);
    ok = start.append(".pdf");
  }
  if (!ok) [[unlikely]] start.clear();
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Export as PDF", kPdfFilters, sizeof(kPdfFilters) / sizeof(kPdfFilters[0]), start.view(),
                     {&WordProcessor::on_export_picked, this}))
    say("The Export as PDF dialog is already open for another window.");
}

void WordProcessor::on_export_picked(void* self, Control&) {
  auto* w = static_cast<WordProcessor*>(self);
  if (w->dialog_->accepted()) w->export_pdf(w->dialog_->selected_path());
}

bool WordProcessor::export_pdf(StringView requested) {
  String path(allocator());
  if (!normalize(requested, &path) || path.empty()) return false;
  if (!fs_) {
    say("There is no disk to save files on.");
    return false;
  }
  const StringView name = name_of(path.view());
  // The PDF's title is the document's name without its extension.
  StringView title = document_name();
  const uint64_t dot = title.rfind('.');
  if (dot != StringView::npos && dot != 0) title = title.first(dot);
  ByteBuffer content(allocator());
  const wordprocessor::Status made = view_.export_pdf(title, &content);
  if (made != wordprocessor::Status::Ok) {
    if (made == wordprocessor::Status::TooLarge) {
      notify(NoticeKind::Error, "\"%1\" could not be exported: the document is too large for a PDF file.", name);
    } else if (made == wordprocessor::Status::InvalidData) {
      notify(NoticeKind::Error, "\"%1\" could not be exported: a font the document uses is damaged.", name);
    } else {
      notify(NoticeKind::Error, "\"%1\" could not be exported. %2", name, file_advice(FileStatus::OutOfMemory, true));
    }
    return false;
  }
  UniquePointer<IFile> file;
  FileStatus status = fs_->open_file(path.view(), OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == FileStatus::Ok) status = file->write(0, content.view(), &written);
  if (status == FileStatus::Ok) status = file->flush();
  file.reset();
  if (status != FileStatus::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be exported. %2", name, file_advice(status, true));
    return false;
  }
  fs_->flush();
  String message(allocator());
  format_message(&message, "Exported \"%1\".", name);
  say(message.view());
  return true;
}

void WordProcessor::on_open_picked(void* self, Control&) {
  auto* w = static_cast<WordProcessor*>(self);
  if (w->dialog_->accepted()) w->read_document(w->dialog_->selected_path());   // (the unsaved changes were dealt with before the dialog opened)
}

void WordProcessor::on_save_picked(void* self, Control&) {
  auto* w = static_cast<WordProcessor*>(self);
  if (w->dialog_->accepted()) w->write_document(w->dialog_->selected_path());
  else w->save_abandoned();
}

bool WordProcessor::open_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested, &path) || path.empty()) return false;
  if (!fs_) {
    say("There is no disk to open files from.");
    return false;
  }
  if (!ready_for(Next::OpenFile, path.view())) return false;
  return read_document(path.view());
}

bool WordProcessor::read_document(StringView path) {
  if (!fs_) return false;
  const StringView name = name_of(path);
  UniquePointer<IFile> file;
  FileStatus status = fs_->open_file(path, OpenMode::Read, &file);
  if (status != FileStatus::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  const uint64_t size = file->size();
  if (size > kMaxFileBytes) {
    notify(NoticeKind::Error, "\"%1\" is too large for Word Processor, which opens documents of up to 64 MB. Open it with another program.", name);
    return false;
  }
  ArrayView<uint8_t> bytes = allocate_view<uint8_t>(allocator(), size ? size : 1);
  uint64_t got = 0;
  status = bytes.empty() ? FileStatus::OutOfMemory : size ? file->read(0, bytes.first(size), &got) : FileStatus::Ok;
  file.reset();
  if (status != FileStatus::Ok) {
    release_view(allocator(), bytes);
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  // A file is what its content says it is; its name only decides between the formats that have no mark of their own (Markdown and text)
  // and between a document and a template.
  const ConstByteView data = bytes.first(got);
  FileFormat named = FileFormat::Text;
  (void)wordprocessor::format_for_name(path, &named);
  const FileFormat format = wordprocessor::detect_format(data, named);
  const wordprocessor::Status read = view_.load(data, format);
  release_view(allocator(), bytes);
  if (read != wordprocessor::Status::Ok) {
    // (the view holds an empty document now: the frame goes with it)
    name_new_document();
    edited();
    moved();
    if (read == wordprocessor::Status::TooLarge) {
      notify(NoticeKind::Error, "\"%1\" has more text than Word Processor can hold. Open it with another program.", name);
    } else if (read == wordprocessor::Status::InvalidData) {
      notify(NoticeKind::Error, "\"%1\" could not be opened: it is damaged, protected with a password, or not of the kind \"%2\".", name,
             wordprocessor::format_info(format).name);
    } else {
      notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(FileStatus::OutOfMemory, false));
    }
    return false;
  }
  format_ = format;
  name_document(path);
  edited();
  moved();
  focus_view();
  String message(allocator());
  format_message(&message, "Opened \"%1\".", name);
  say(message.view());
  return true;
}

bool WordProcessor::save_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested.empty() ? this->path() : requested, &path) || path.empty()) {
    ask_save_as();   // nowhere to save to yet: the same as Save As
    return false;
  }
  return write_document(path.view());
}

bool WordProcessor::write_document(StringView path) {
  if (!fs_) {
    save_abandoned();
    say("There is no disk to save files on.");
    return false;
  }
  // The name's extension says the format; a name without one this application knows keeps the document's format.
  FileFormat format = format_;
  (void)wordprocessor::format_for_name(path, &format);
  ByteBuffer content(allocator());
  const wordprocessor::Status saved_as = view_.save(format, &content);
  if (saved_as != wordprocessor::Status::Ok) {
    save_abandoned();
    if (saved_as == wordprocessor::Status::TooLarge) {
      notify(NoticeKind::Error, "\"%1\" could not be saved: the document is too large for a %2.", name_of(path), wordprocessor::format_info(format).name);
    } else {
      notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(FileStatus::OutOfMemory, true));
    }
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
  view_.mark_saved();
  format_ = format;
  update_menus();
  String message(allocator());
  const char* text = format == FileFormat::Text       ? "Saved \"%1\" as plain text: its formatting is not in the file."
                     : format == FileFormat::Markdown ? "Saved \"%1\" as Markdown: its fonts, sizes, colours, alignment and spacing are not in the file."
                                                      : "Saved \"%1\".";
  format_message(&message, text, document_name());
  say(message.view());
  document_saved();   // (what waited for the save - New, Open, closing - goes ahead)
  return true;
}

bool WordProcessor::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  const bool shift = (args.modifiers & hardware::modifier::kShift) != 0;
  if (args.modifiers & hardware::modifier::kControl) {
    switch (args.usage) {
      case key::kA + 4:                                    // E (with Shift: Export as PDF)
        if (shift) ask_export_pdf();
        else align_center();
        return true;
      case key::kA + 5: show_find(false); return true;     // F
      case key::kA + 7: show_find(true); return true;      // H
      case key::kA + 9: align_justify(); return true;      // J
      case key::kA + 11: align_left(); return true;        // L
      case key::kA + 13: new_document(); return true;      // N
      case key::kA + 14: ask_open(); return true;          // O
      case key::kA + 15: ask_print(); return true;         // P
      case key::kA + 17: align_right(); return true;       // R
      case key::kA + 18:                                   // S
        if (shift) ask_save_as();
        else if (can_save()) save_file();
        return true;
      case 0x1E: single_spacing(); return true;            // 1
      case 0x1F: double_spacing(); return true;            // 2
      case 0x22: wide_spacing(); return true;              // 5
      case 0x27: zoom_actual(); return true;               // 0
      case 0x2E: zoom_in(); return true;                   // =
      case 0x2D: zoom_out(); return true;                  // -
      case 0x30: larger_text(); return true;               // ]
      case 0x2F: smaller_text(); return true;              // [
      default: break;
    }
  }
  if (args.usage == key::kF1 + 5) {   // F6: between the document and the format bar (Tab is a character in the document)
    if (Window* w = window()) w->set_focus(view_.focused() ? static_cast<Control*>(&font_) : static_cast<Control*>(&view_));
    return true;
  }
  if (args.usage == key::kF1 + 2) {   // F3 (with Shift: the one before)
    find_next(!shift);
    return true;
  }
  if (find_bar_.visible()) {
    if (args.usage == key::kEscape) {
      hide_find();
      return true;
    }
    // Enter in the find bar's boxes looks for the next one.
    if (args.usage == key::kEnter && (find_box_.focused() || replace_box_.focused())) {
      find_next(!shift);
      return true;
    }
  }
  return Frame::on_key(args);
}

}  // namespace desktop
