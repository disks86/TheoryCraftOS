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

#include "Desktop/VideoEditorDialogs.hpp"

#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {

const FileDialog::Filter kMp4Filters[] = {{"MP4 Videos", "mp4"}, {"All Files", "*"}};
const FileDialog::Filter kWavFilters[] = {{"WAV Sounds", "wav"}, {"All Files", "*"}};

void centre(Frame& frame, WindowManager& manager, int32_t width, int32_t height) {
  const Rect2D all = manager.dialog_area();
  const int32_t x = (static_cast<int32_t>(all.width) - width) / 2, y = (static_cast<int32_t>(all.height) - height) / 3;
  frame.set_bounds({all.x + (x > 0 ? x : 0), all.y + (y > 0 ? y : 0), static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

void dialog_frame(Frame& frame, const char* title) {
  frame.set_title(title);
  frame.set_minimize_enabled(false);
  frame.set_maximize_enabled(false);
  frame.set_resizable(false);
  frame.set_escape_closes(true);
  frame.set_padding(Insets::all(10));
}

// The row of buttons at the bottom: pushed to the right, the default one first.
void button_row(StackRow& row, Panel& spacer, Panel& gap, Button& first, const char* first_text, Button& second, const char* second_text) {
  row.set_dock(DockStyle::Bottom);
  row.set_size(0, 28);
  spacer.set_style(PanelStyle::Transparent);
  spacer.set_dock(DockStyle::Fill);
  first.set_text(first_text);
  first.set_size(96, 0);
  first.set_default(true);
  gap.set_style(PanelStyle::Transparent);
  gap.set_size(10, 0);
  second.set_text(second_text);
  second.set_size(96, 0);
  Control* const along[] = {&spacer, &first, &gap, &second};
  for (Control* c : along) row.add(c);
}

// `path` with its extension (if any) replaced by `extension` (".mp4").
bool with_extension(StringView path, StringView extension, String* out) {
  const uint64_t slash = path.rfind('/'), dot = path.rfind('.');
  const bool has = dot != StringView::npos && (slash == StringView::npos || dot > slash);
  return out->assign(has ? path.first(dot) : path) && out->append(extension);
}

}  // namespace

void DialogRow::build(const char* text, Control& field, Control* after, int32_t height, int32_t label_width) {
  label.set_text(text);
  label.set_dock(DockStyle::Left);
  label.set_size(label_width, 0);
  panel.set_style(PanelStyle::Transparent);
  panel.set_dock(DockStyle::Top);
  panel.set_size(0, height);
  panel.set_padding(Insets{0, 2, 0, 2});
  panel.add(&label);
  if (after) {
    after->set_dock(DockStyle::Right);
    panel.add(after);
  }
  field.set_dock(DockStyle::Fill);
  panel.add(&field);
}

// --- Export -----------------------------------------------------------------------------------------------------------------------------

ExportVideoDialog::ExportVideoDialog(allocators::IAllocator& allocator)
    : Frame(allocator), column_(allocator), summary_(allocator), file_row_(allocator), format_row_(allocator), part_row_(allocator), quality_row_(allocator),
      sound_row_(allocator), file_(allocator), browse_(allocator), format_(allocator), part_(allocator), quality_(allocator), sound_(allocator), space_(allocator),
      spacer_(allocator), gap_(allocator), buttons_(allocator), export_(allocator), cancel_(allocator) {
  dialog_frame(*this, "Export");
  column_.set_dock(DockStyle::Fill);
  summary_.set_size(0, 36);
  summary_.set_lines(2);
  column_.add(&summary_);
  browse_.set_text("Browse...");
  browse_.set_size(90, 0);
  browse_.on_click(Handler::immediate(&ExportVideoDialog::on_browse, this));
  file_.on_changed(Handler::immediate(&ExportVideoDialog::on_changed, this));
  file_row_.build("File:", file_, &browse_);
  format_.add_item("MP4 video (H.264 picture, AAC sound)");
  format_.add_item("WAV sound only");
  format_.set_selected_index(0);
  format_.on_selection_changed(Handler::immediate(&ExportVideoDialog::on_format, this));
  format_row_.build("Format:", format_);
  part_.add_item("The whole project");
  part_.add_item("The zone (between the in and out points)");
  part_.set_selected_index(0);
  part_row_.build("Part:", part_);
  quality_.set_range(1, 100);
  quality_.set_value(70);
  quality_row_.build("Quality:", quality_);
  sound_.set_text("Include the sound");
  sound_.set_checked(true);
  sound_row_.build("Sound:", sound_);
  DialogRow* const rows[] = {&file_row_, &format_row_, &part_row_, &quality_row_, &sound_row_};
  for (DialogRow* r : rows) column_.add(&r->panel);
  space_.set_style(PanelStyle::Transparent);
  space_.set_dock(DockStyle::Fill);
  column_.add(&space_);
  add(&column_);
  button_row(buttons_, spacer_, gap_, export_, "Export", cancel_, "Cancel");
  export_.on_click(Handler::immediate(&ExportVideoDialog::on_export, this));
  cancel_.on_click(Handler::immediate(&ExportVideoDialog::on_cancel, this));
  add(&buttons_);
}

bool ExportVideoDialog::show(WindowManager& manager, StringView path, bool zone, StringView summary, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  accepted_ = false;
  on_closed(result);
  summary_.set_text(summary);
  static_cast<void>(file_.set_text(path));
  // (the format follows the name that was offered)
  const bool wav = path.size() > 4 && (path.substr(path.size() - 4).equals(".wav") || path.substr(path.size() - 4).equals(".WAV"));
  format_.set_selected_index(wav ? 1 : 0);
  part_.set_enabled(zone);
  part_.set_selected_index(zone ? part_.selected_index() : 0);
  update();
  centre(*this, manager, kWidth, kHeight);
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* w = window()) {
    w->layout();
    w->set_focus(&file_);
  }
  return true;
}

videoedit::ExportSettings ExportVideoDialog::settings() const {
  videoedit::ExportSettings s;
  s.format = format_.selected_index() == 1 ? videoedit::ExportFormat::Wav : videoedit::ExportFormat::Mp4;
  s.quality = static_cast<uint32_t>(quality_.value());
  s.sound = sound_.checked();
  return s;
}

void ExportVideoDialog::update() {
  const bool mp4 = format_.selected_index() != 1;
  quality_.set_enabled(mp4);
  sound_.set_enabled(mp4);
  browse_.set_enabled(files_ != nullptr);
  export_.set_enabled(!file_.text().trimmed().empty());
}

void ExportVideoDialog::on_changed(void* self, Control&) {
  UiGuard lock(static_cast<ExportVideoDialog*>(self));
  static_cast<ExportVideoDialog*>(self)->update();
}

void ExportVideoDialog::on_format(void* self, Control&) {
  auto* d = static_cast<ExportVideoDialog*>(self);
  UiGuard lock(d);
  String path(d->allocator());
  if (!d->file_.text().empty() && with_extension(d->file_.text(), d->format_.selected_index() == 1 ? ".wav" : ".mp4", &path)) static_cast<void>(d->file_.set_text(path.view()));
  d->update();
}

void ExportVideoDialog::on_browse(void* self, Control&) {
  auto* d = static_cast<ExportVideoDialog*>(self);
  if (!d->files_ || !d->manager()) return;
  const bool wav = d->format_.selected_index() == 1;
  if (!d->files_->show(*d->manager(), FileDialog::Mode::Save, "Export To", wav ? kWavFilters : kMp4Filters, 2, d->file_.text(), {&ExportVideoDialog::on_browsed, d}))
    d->summary_.set_text("The Save As dialog is open for another window. Type the file's name instead.");
}

void ExportVideoDialog::on_browsed(void* self, Control&) {
  auto* d = static_cast<ExportVideoDialog*>(self);
  UiGuard lock(d);
  if (d->files_->accepted()) static_cast<void>(d->file_.set_text(d->files_->selected_path()));
  d->update();
  if (Window* w = d->window()) w->set_focus(&d->export_);
}

void ExportVideoDialog::on_export(void* self, Control&) {
  auto* d = static_cast<ExportVideoDialog*>(self);
  if (!d->export_.enabled()) return;
  d->accepted_ = true;
  d->close();
}

void ExportVideoDialog::on_cancel(void* self, Control&) { static_cast<ExportVideoDialog*>(self)->close(); }

bool ExportVideoDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter && export_.enabled()) {
    export_.click();
    return true;
  }
  return Frame::on_key(args);
}

// --- Titles -----------------------------------------------------------------------------------------------------------------------------

VideoTitleDialog::VideoTitleDialog(allocators::IAllocator& allocator)
    : Frame(allocator), column_(allocator), text_row_(allocator), size_row_(allocator), align_row_(allocator), place_row_(allocator), color_row_(allocator),
      text_(allocator), size_(allocator), bold_(allocator), box_(allocator), align_(allocator), place_(allocator), color_(allocator), color_name_(allocator),
      space_(allocator), spacer_(allocator), gap_(allocator), buttons_(allocator), ok_(allocator), cancel_(allocator) {
  dialog_frame(*this, "Title");
  column_.set_dock(DockStyle::Fill);
  text_.set_max_length(static_cast<uint32_t>(videoedit::Project::kMaxTextBytes));
  text_.set_enter_command(true);   // (Enter is a new line in the text; Ctrl+Enter goes to the dialog: OK)
  text_.on_changed(Handler::immediate(&VideoTitleDialog::on_text, this));
  text_row_.build("Text:", text_, nullptr, 96);
  size_.set_range(8, 720);
  size_.set_step(8);
  bold_.set_text("Bold");
  bold_.set_size(80, 0);
  size_row_.build("Size:", size_, &bold_);
  static constexpr StringView kAligns[] = {"Left", "Centered", "Right"};
  for (const StringView& a : kAligns) align_.add_item(a);
  align_row_.build("Lines:", align_);
  static constexpr StringView kPlaces[] = {"At the top", "In the middle", "At the bottom"};
  for (const StringView& p : kPlaces) place_.add_item(p);
  place_row_.build("Place:", place_);
  color_.set_text("Text Color...");
  color_.set_size(110, 0);
  color_.on_click(Handler::immediate(&VideoTitleDialog::on_color, this));
  box_.set_text("Dark box behind the text");
  color_row_.build("Look:", box_, &color_);
  DialogRow* const rows[] = {&text_row_, &size_row_, &align_row_, &place_row_, &color_row_};
  for (DialogRow* r : rows) column_.add(&r->panel);
  space_.set_style(PanelStyle::Transparent);
  space_.set_dock(DockStyle::Fill);
  column_.add(&space_);
  add(&column_);
  button_row(buttons_, spacer_, gap_, ok_, "OK", cancel_, "Cancel");
  ok_.on_click(Handler::immediate(&VideoTitleDialog::on_ok, this));
  cancel_.on_click(Handler::immediate(&VideoTitleDialog::on_cancel, this));
  add(&buttons_);
}

bool VideoTitleDialog::show(WindowManager& manager, StringView title, StringView text, const videoedit::TitleStyle& style, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  accepted_ = false;
  on_closed(result);
  set_title(title);
  static_cast<void>(text_.set_text(text));
  size_.set_value(style.size);
  bold_.set_checked(style.bold);
  box_.set_checked((style.box >> 24) != 0);
  align_.set_selected_index(static_cast<int32_t>(style.align));
  place_.set_selected_index(static_cast<int32_t>(style.place));
  color_value_ = style.color;
  color_.set_enabled(colors_ != nullptr);
  ok_.set_enabled(!text.trimmed().empty());
  centre(*this, manager, kWidth, kHeight);
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* w = window()) {
    w->layout();
    w->set_focus(&text_);
  }
  return true;
}

videoedit::TitleStyle VideoTitleDialog::style() const {
  videoedit::TitleStyle s;
  s.size = static_cast<uint16_t>(size_.value());
  s.bold = bold_.checked();
  s.box = box_.checked() ? 0xA0000000u : 0;
  const int32_t align = align_.selected_index(), place = place_.selected_index();
  s.align = align >= 0 && align < 3 ? static_cast<videoedit::TextAlign>(align) : videoedit::TextAlign::Center;
  s.place = place >= 0 && place < 3 ? static_cast<videoedit::TextPlace>(place) : videoedit::TextPlace::Bottom;
  s.color = color_value_ | 0xFF000000u;
  return s;
}

void VideoTitleDialog::on_text(void* self, Control&) {
  auto* d = static_cast<VideoTitleDialog*>(self);
  UiGuard lock(d);
  d->ok_.set_enabled(!d->text_.text().trimmed().empty());
}

void VideoTitleDialog::on_color(void* self, Control&) {
  auto* d = static_cast<VideoTitleDialog*>(self);
  if (!d->colors_ || !d->manager()) return;
  static_cast<void>(d->colors_->show(*d->manager(), "Text Color", d->color_value_, {&VideoTitleDialog::on_color_picked, d}));
}

void VideoTitleDialog::on_color_picked(void* self, Control&) {
  auto* d = static_cast<VideoTitleDialog*>(self);
  UiGuard lock(d);
  if (d->colors_->accepted()) d->color_value_ = d->colors_->color();
  if (Window* w = d->window()) w->set_focus(&d->ok_);
}

void VideoTitleDialog::on_ok(void* self, Control&) {
  auto* d = static_cast<VideoTitleDialog*>(self);
  if (!d->ok_.enabled()) return;
  d->accepted_ = true;
  d->close();
}

void VideoTitleDialog::on_cancel(void* self, Control&) { static_cast<VideoTitleDialog*>(self)->close(); }

bool VideoTitleDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter && ok_.enabled()) {
    ok_.click();
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
