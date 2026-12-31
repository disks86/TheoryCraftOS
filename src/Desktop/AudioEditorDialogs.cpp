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

#include "Desktop/AudioEditorDialogs.hpp"

#include "Desktop/VideoEditorDialogs.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {

const FileDialog::Filter kExportFilters[] = {{"All Sounds", "wav;aiff;aif;au;flac;aac;mp3;ogg;opus;wv;tta;qoa;caf;m4a;oga;spx"},
                                             {"WAV Sound", "wav"},
                                             {"AIFF Sound", "aiff"},
                                             {"AU Sound", "au"},
                                             {"FLAC Sound", "flac"},
                                             {"AAC Sound", "aac"},
                                             {"MP3 Sound", "mp3"},
                                             {"Ogg Vorbis Sound", "ogg"},
                                             {"Ogg Opus Sound", "opus"},
                                             {"WavPack Sound", "wv"},
                                             {"TTA Sound", "tta"},
                                             {"QOA Sound", "qoa"},
                                             {"CAF Sound", "caf"},
                                             {"ALAC Sound", "m4a"},
                                             {"Ogg FLAC Sound", "oga"},
                                             {"Ogg Speex Sound", "spx"},
                                             {"All Files", "*"}};
constexpr uint32_t kExportFilterCount = sizeof(kExportFilters) / sizeof(kExportFilters[0]);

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

bool with_extension(StringView path, StringView extension, String* out) {
  const uint64_t slash = path.rfind('/'), dot = path.rfind('.');
  const bool has = dot != StringView::npos && (slash == StringView::npos || dot > slash);
  return out->assign(has ? path.first(dot) : path) && out->append(extension);
}

}  // namespace

// --- Export -----------------------------------------------------------------------------------------------------------------------------

ExportAudioDialog::ExportAudioDialog(allocators::IAllocator& allocator)
    : Frame(allocator), column_(allocator), summary_(allocator), file_row_(allocator), format_row_(allocator), bitrate_row_(allocator),
      selection_row_(allocator), file_(allocator), browse_(allocator), format_(allocator), bitrate_(allocator), selection_(allocator), space_(allocator),
      spacer_(allocator), gap_(allocator), buttons_(allocator), export_(allocator), cancel_(allocator) {
  dialog_frame(*this, "Export");
  column_.set_dock(DockStyle::Fill);
  summary_.set_size(0, 36);
  summary_.set_lines(2);
  column_.add(&summary_);
  browse_.set_text("Browse...");
  browse_.set_size(90, 0);
  browse_.on_click(Handler::immediate(&ExportAudioDialog::on_browse, this));
  file_.on_changed(Handler::immediate(&ExportAudioDialog::on_changed, this));
  file_row_.build("File:", file_, &browse_);
  for (uint32_t i = 0; i < static_cast<uint32_t>(audioedit::Format::kCount); ++i) {
    const audioedit::FormatInfo& info = audioedit::format_info(static_cast<audioedit::Format>(i));
    String text(allocator);
    static_cast<void>(text.assign(info.name));
    static_cast<void>(text.append(" ("));
    static_cast<void>(text.append(info.extension));
    static_cast<void>(text.push_back(')'));
    static_cast<void>(format_.add_item(text.view()));
  }
  format_.set_selected_index(0);
  format_.on_selection_changed(Handler::immediate(&ExportAudioDialog::on_format, this));
  format_row_.build("Format:", format_);
  bitrate_.set_range(16000, 320000);
  bitrate_.set_step(16000);
  bitrate_.set_value(192000);
  bitrate_row_.build("Bitrate (bits/s):", bitrate_);
  selection_.set_text("Export the selection only");
  selection_row_.build("Part:", selection_);
  DialogRow* const rows[] = {&file_row_, &format_row_, &bitrate_row_, &selection_row_};
  for (DialogRow* r : rows) column_.add(&r->panel);
  space_.set_style(PanelStyle::Transparent);
  space_.set_dock(DockStyle::Fill);
  column_.add(&space_);
  add(&column_);
  button_row(buttons_, spacer_, gap_, export_, "Export", cancel_, "Cancel");
  export_.on_click(Handler::immediate(&ExportAudioDialog::on_export, this));
  cancel_.on_click(Handler::immediate(&ExportAudioDialog::on_cancel, this));
  add(&buttons_);
}

bool ExportAudioDialog::show(WindowManager& manager, StringView path, bool has_selection, StringView summary, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  accepted_ = false;
  on_closed(result);
  summary_.set_text(summary);
  static_cast<void>(file_.set_text(path));
  selection_.set_checked(has_selection && selection_.checked());
  selection_.set_enabled(has_selection);
  audioedit::Format f = audioedit::Format::Wav;
  if (audioedit::format_for_name(path, &f)) format_.set_selected_index(static_cast<int32_t>(f));
  update();
  centre(*this, manager, kWidth, kHeight);
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* w = window()) {
    w->layout();
    w->set_focus(&file_);
  }
  return true;
}

audioedit::Format ExportAudioDialog::format() const {
  const int32_t index = format_.selected_index();
  if (index < 0 || index >= static_cast<int32_t>(audioedit::Format::kCount)) return audioedit::Format::Wav;
  return static_cast<audioedit::Format>(index);
}

void ExportAudioDialog::update() {
  const audioedit::Format f = format();
  const bool lossy = f == audioedit::Format::Aac || f == audioedit::Format::Mp3 || f == audioedit::Format::Opus;
  bitrate_.set_enabled(lossy);
  browse_.set_enabled(files_ != nullptr);
  export_.set_enabled(!file_.text().trimmed().empty());
}

void ExportAudioDialog::on_changed(void* self, Control&) {
  auto* d = static_cast<ExportAudioDialog*>(self);
  UiGuard lock(d);
  d->update();
}

void ExportAudioDialog::on_format(void* self, Control&) {
  auto* d = static_cast<ExportAudioDialog*>(self);
  UiGuard lock(d);
  String path(d->allocator());
  if (!d->file_.text().empty() && with_extension(d->file_.text(), audioedit::format_info(d->format()).extension, &path))
    static_cast<void>(d->file_.set_text(path.view()));
  d->update();
}

void ExportAudioDialog::on_browse(void* self, Control&) {
  auto* d = static_cast<ExportAudioDialog*>(self);
  if (!d->files_ || !d->manager()) return;
  if (!d->files_->show(*d->manager(), FileDialog::Mode::Save, "Export To", kExportFilters, kExportFilterCount, d->file_.text(),
                       {&ExportAudioDialog::on_browsed, d}))
    d->summary_.set_text("The Save As dialog is open for another window. Type the file's name instead.");
}

void ExportAudioDialog::on_browsed(void* self, Control&) {
  auto* d = static_cast<ExportAudioDialog*>(self);
  UiGuard lock(d);
  if (d->files_->accepted()) {
    static_cast<void>(d->file_.set_text(d->files_->selected_path()));
    audioedit::Format f = audioedit::Format::Wav;
    if (audioedit::format_for_name(d->files_->selected_path(), &f)) d->format_.set_selected_index(static_cast<int32_t>(f));
  }
  d->update();
  if (Window* w = d->window()) w->set_focus(&d->export_);
}

void ExportAudioDialog::on_export(void* self, Control&) {
  auto* d = static_cast<ExportAudioDialog*>(self);
  if (!d->export_.enabled()) return;
  d->accepted_ = true;
  d->close();
}

void ExportAudioDialog::on_cancel(void* self, Control&) { static_cast<ExportAudioDialog*>(self)->close(); }

bool ExportAudioDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter && export_.enabled()) {
    export_.click();
    return true;
  }
  return Frame::on_key(args);
}

// --- One number -------------------------------------------------------------------------------------------------------------------------

AudioValueDialog::AudioValueDialog(allocators::IAllocator& allocator)
    : Frame(allocator), column_(allocator), value_row_(allocator), number_(allocator), space_(allocator), spacer_(allocator), gap_(allocator),
      buttons_(allocator), ok_(allocator), cancel_(allocator) {
  column_.set_dock(DockStyle::Fill);
  value_row_.build("", number_);
  column_.add(&value_row_.panel);
  space_.set_style(PanelStyle::Transparent);
  space_.set_dock(DockStyle::Fill);
  column_.add(&space_);
  add(&column_);
  button_row(buttons_, spacer_, gap_, ok_, "OK", cancel_, "Cancel");
  ok_.on_click(Handler::immediate(&AudioValueDialog::on_ok, this));
  cancel_.on_click(Handler::immediate(&AudioValueDialog::on_cancel, this));
  add(&buttons_);
}

bool AudioValueDialog::show(WindowManager& manager, StringView title, StringView prompt, int32_t minimum, int32_t maximum, int32_t step, int32_t value,
                            StringView ok_text, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  accepted_ = false;
  on_closed(result);
  set_title(title);
  value_row_.label.set_text(prompt);
  ok_.set_text(ok_text);
  number_.set_range(minimum, maximum);
  number_.set_step(step ? step : 1);
  number_.set_value(value);
  centre(*this, manager, kWidth, kHeight);
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* w = window()) {
    w->layout();
    w->set_focus(&number_);
  }
  return true;
}

void AudioValueDialog::on_ok(void* self, Control&) {
  auto* d = static_cast<AudioValueDialog*>(self);
  d->accepted_ = true;
  d->close();
}

void AudioValueDialog::on_cancel(void* self, Control&) { static_cast<AudioValueDialog*>(self)->close(); }

bool AudioValueDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter) {
    ok_.click();
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
