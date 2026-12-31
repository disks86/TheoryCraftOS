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

#include "Desktop/AudioEditor.hpp"

#include "Desktop/Format.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using filesystem::IFile;
using filesystem::OpenMode;
using filesystem::Status;
using FileStatus = filesystem::Status;

namespace {

uint32_t g_sounds = 0;

StringView name_of(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? path : path.substr(slash + 1);
}

// The text with a leading '/' and no surrounding blanks.
bool normalize_path(StringView in, String* out) {
  uint64_t from = 0, to = in.size();
  while (from < to && in[from] == ' ') ++from;
  while (to > from && in[to - 1] == ' ') --to;
  out->clear();
  if (from == to) return true;
  if (in[from] != '/' && !out->push_back('/')) [[unlikely]] return false;
  return out->append(in.substr(from, to - from));
}

const FileDialog::Filter kOpenFilters[] = {
    {"Sounds and Audio Projects", "tcaudio;wav;wave;aif;aiff;au;snd;flac;ogg;oga;opus;mp3;aac;m4a;mp4;mov;weba;webm;mka;wv;tta;qoa;caf;spx"},
    {"Audio Editor Projects", "tcaudio"},
    {"Sounds", "wav;wave;aif;aiff;au;snd;flac;ogg;oga;opus;mp3;aac;m4a;mp4;mov;weba;webm;mka;wv;tta;qoa;caf;spx"},
    {"All Files", "*"}};
constexpr uint32_t kOpenFilterCount = sizeof(kOpenFilters) / sizeof(kOpenFilters[0]);

const FileDialog::Filter kSaveFilters[] = {{"Audio Editor Projects", "tcaudio"},
                                           {"WAV Sounds", "wav"},
                                           {"AIFF Sounds", "aiff"},
                                           {"AU Sounds", "au"},
                                           {"FLAC Sounds", "flac"},
                                           {"AAC Sounds", "aac"},
                                           {"MP3 Sounds", "mp3"},
                                           {"Ogg Vorbis Sounds", "ogg"},
                                           {"Ogg Opus Sounds", "opus"},
                                           {"WavPack Sounds", "wv"},
                                           {"TTA Sounds", "tta"},
                                           {"QOA Sounds", "qoa"},
                                           {"CAF Sounds", "caf"},
                                           {"ALAC Sounds", "m4a"},
                                           {"Ogg FLAC Sounds", "oga"},
                                           {"Ogg Speex Sounds", "spx"},
                                           {"All Files", "*"}};
constexpr uint32_t kSaveFilterCount = sizeof(kSaveFilters) / sizeof(kSaveFilters[0]);

}  // namespace

// --- Setting up -------------------------------------------------------------------------------------------------------------------------

AudioEditor::AudioEditor(allocators::IAllocator& allocator)
    : DocumentFrame(allocator, "Audio Editor", "Sound", &g_sounds),
      doc_(allocator),
      menu_(allocator),
      waveform_(allocator),
      status_bar_(allocator),
      status_(allocator),
      time_(allocator),
      info_(allocator),
      export_dialog_(allocator),
      value_dialog_(allocator) {
  set_bounds({40, 24, 940, 640});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);
  doc_.reset_empty(48000, 2);
  waveform_.set_document(&doc_);
  waveform_.on_selection_changed(Handler::immediate(&AudioEditor::on_waveform_changed, this));
  waveform_.on_playhead_changed(Handler::immediate(&AudioEditor::on_waveform_playhead, this));
  waveform_.on_tick(Handler::immediate(&AudioEditor::on_waveform_tick, this));

  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&AudioEditor::on_menu_opening, this));
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New", {&AudioEditor::call_new, this}, "Ctrl+N");
    open_item_ = file->add_item("Open...", {&AudioEditor::call_open, this}, "Ctrl+O");
    save_item_ = file->add_item("Save", {&AudioEditor::call_save, this}, "Ctrl+S");
    save_as_item_ = file->add_item("Save As...", {&AudioEditor::call_save_as, this}, "Ctrl+Shift+S");
    export_item_ = file->add_item("Export...", {&AudioEditor::call_export, this}, "Ctrl+E");
    file->add_separator();
    file->add_item("Exit", {&AudioEditor::call_exit, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    undo_item_ = edit->add_item("Undo", {&AudioEditor::call_undo, this}, "Ctrl+Z");
    redo_item_ = edit->add_item("Redo", {&AudioEditor::call_redo, this}, "Ctrl+Y");
    edit->add_separator();
    cut_item_ = edit->add_item("Cut", {&AudioEditor::call_cut, this}, "Ctrl+X");
    copy_item_ = edit->add_item("Copy", {&AudioEditor::call_copy, this}, "Ctrl+C");
    paste_item_ = edit->add_item("Paste", {&AudioEditor::call_paste, this}, "Ctrl+V");
    delete_item_ = edit->add_item("Delete", {&AudioEditor::call_delete, this}, "Del");
    edit->add_separator();
    select_all_item_ = edit->add_item("Select All", {&AudioEditor::call_select_all, this}, "Ctrl+A");
    select_none_item_ = edit->add_item("Select None", {&AudioEditor::call_select_none, this}, "Esc");
    edit->add_separator();
    duplicate_item_ = edit->add_item("Duplicate", {&AudioEditor::call_duplicate, this}, "Ctrl+D");
    trim_item_ = edit->add_item("Trim to Selection", {&AudioEditor::call_trim, this});
    insert_item_ = edit->add_item("Insert Silence...", {&AudioEditor::call_insert_silence, this});
  }
  if (Menu* view = menu_.add_menu("View")) {
    zoom_in_item_ = view->add_item("Zoom In", {&AudioEditor::call_zoom_in, this}, "Ctrl+=");
    zoom_out_item_ = view->add_item("Zoom Out", {&AudioEditor::call_zoom_out, this}, "Ctrl+-");
    zoom_fit_item_ = view->add_item("Fit to Window", {&AudioEditor::call_zoom_fit, this}, "Ctrl+0");
    view->add_separator();
    view->add_item("Go to Start", {&AudioEditor::call_go_start, this}, "Home");
    view->add_item("Go to End", {&AudioEditor::call_go_end, this}, "End");
  }
  if (Menu* effect = menu_.add_menu("Effect")) {
    amplify_item_ = effect->add_item("Amplify...", {&AudioEditor::call_amplify, this});
    normalize_item_ = effect->add_item("Normalize...", {&AudioEditor::call_normalize, this});
    effect->add_separator();
    fade_in_item_ = effect->add_item("Fade In", {&AudioEditor::call_fade_in, this});
    fade_out_item_ = effect->add_item("Fade Out", {&AudioEditor::call_fade_out, this});
    effect->add_separator();
    reverse_item_ = effect->add_item("Reverse", {&AudioEditor::call_reverse, this});
    invert_item_ = effect->add_item("Invert", {&AudioEditor::call_invert, this});
    silence_item_ = effect->add_item("Silence", {&AudioEditor::call_silence, this});
    effect->add_separator();
    resample_item_ = effect->add_item("Change Sample Rate...", {&AudioEditor::call_resample, this});
  }
  if (Menu* transport = menu_.add_menu("Transport")) {
    play_item_ = transport->add_item("Play / Pause", {&AudioEditor::call_play, this}, "Space");
    stop_item_ = transport->add_item("Stop", {&AudioEditor::call_stop, this});
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Audio Editor", {&AudioEditor::call_about, this});

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  info_.set_dock(DockStyle::Right);
  info_.set_size(290, 0);
  time_.set_dock(DockStyle::Right);
  time_.set_size(190, 0);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&info_);
  status_bar_.add(&time_);
  status_bar_.add(&status_);

  waveform_.set_dock(DockStyle::Fill);
  add(&menu_);
  add(&status_bar_);
  add(&waveform_);

  update_menus();
  update_info();
  update_time();
  say("Choose File > Open to edit a sound, or Edit > Insert Silence to start a new one.");
}

AudioEditor::~AudioEditor() { stop_playback(); }

void AudioEditor::set_file_system(filesystem::IFileSystem* fs) {
  UiGuard lock(this);
  stop_playback();
  fs_ = fs;
  update_menus();
}

void AudioEditor::set_media_services(audio::AudioMixer* mixer) {
  UiGuard lock(this);
  stop_playback();
  mixer_ = mixer;
  update_menus();
}

void AudioEditor::document_changed() {
  UiGuard lock(this);
  waveform_.document_changed();
  update_menus();
  update_time();
  update_info();
}

bool AudioEditor::report(audioedit::Status status, StringView done) {
  if (status != audioedit::Status::Ok) {
    say(audioedit::status_text(status));
    return false;
  }
  document_changed();
  say(done);
  return true;
}

// --- Files ------------------------------------------------------------------------------------------------------------------------------

bool AudioEditor::open_file(StringView requested) {
  String path(allocator());
  if (!normalize_path(requested, &path) || path.empty()) return false;
  if (!ready_for(Next::OpenFile, path.view())) return false;
  return read_document(path.view());
}

bool AudioEditor::new_document() {
  if (!ready_for(Next::New)) return false;
  return start_new();
}

bool AudioEditor::start_new() {
  stop_playback();
  doc_.reset_empty(48000, 2);
  waveform_.set_document(&doc_);
  waveform_.set_playhead(0);
  name_new_document();
  document_changed();
  say("New sound. Use Edit > Insert Silence to add silence, or File > Open to edit a sound.");
  return true;
}

bool AudioEditor::save_file(StringView requested) {
  String path(allocator());
  if (!normalize_path(requested.empty() ? this->path() : requested, &path) || path.empty()) {
    ask_save_as();
    return false;
  }
  return write_document(path.view());
}

void AudioEditor::show_open_dialog() {
  if (!can_open() || !manager()) return;
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kAudio, ".tcaudio", false, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kOpenFilters, kOpenFilterCount, start.view(), {&AudioEditor::on_open_picked, this}))
    say("The Open dialog is already open for another window.");
}

void AudioEditor::ask_open() {
  if (!can_open() || !manager()) return;
  if (ready_for(Next::Open)) show_open_dialog();
}

void AudioEditor::ask_save_as() {
  if (!can_open() || !manager()) {
    save_abandoned();
    return;
  }
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kAudio, ".tcaudio", true, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save As", kSaveFilters, kSaveFilterCount, start.view(), {&AudioEditor::on_save_picked, this})) {
    save_abandoned();
    say("The Save As dialog is already open for another window.");
  }
}

void AudioEditor::on_open_picked(void* self, Control&) {
  auto* e = static_cast<AudioEditor*>(self);
  if (e->dialog_->accepted()) e->read_document(e->dialog_->selected_path());
}

void AudioEditor::on_save_picked(void* self, Control&) {
  auto* e = static_cast<AudioEditor*>(self);
  if (e->dialog_->accepted()) e->write_document(e->dialog_->selected_path());
  else e->save_abandoned();
}

void AudioEditor::carry_out(Next next, StringView path) {
  if (next == Next::New) start_new();
  else if (next == Next::Open) show_open_dialog();
  else if (next == Next::OpenFile) read_document(path);
}

bool AudioEditor::read_document(StringView requested) {
  if (!fs_) return false;
  String path(allocator());
  if (!normalize_path(requested, &path) || path.empty()) return false;
  const StringView name = name_of(path.view());
  UniquePointer<IFile> file;
  FileStatus status = fs_->open_file(path.view(), OpenMode::Read, &file);
  if (status != FileStatus::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  const uint64_t size = file->size();
  if (size > kMaxFileBytes) {
    file.reset();
    notify(NoticeKind::Error, "\"%1\" is too large for Audio Editor, which opens sounds of up to 512 MB.", name);
    return false;
  }
  ArrayView<uint8_t> bytes = allocate_view<uint8_t>(allocator(), size ? size : 1);
  uint64_t got = 0;
  status = bytes.empty() ? FileStatus::OutOfMemory : size ? file->read(0, bytes.first(size), &got) : FileStatus::Ok;
  file.reset();
  if (status == FileStatus::Ok && got != size) status = FileStatus::NotFound;
  audioedit::Status loaded = audioedit::Status::Ok;
  if (status == FileStatus::Ok) {
    stop_playback();
    loaded = doc_.load(ConstByteView(bytes.data(), got));
  }
  release_view(allocator(), bytes);
  if (status != FileStatus::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  if (loaded != audioedit::Status::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, audioedit::status_text(loaded));
    return false;
  }
  String saved(allocator());
  if (!saved.assign(path.view())) [[unlikely]] {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(FileStatus::OutOfMemory, false));
    return false;
  }
  name_document(saved.view());
  waveform_.set_document(&doc_);
  waveform_.set_playhead(0);
  document_changed();
  String message(allocator());
  format_message(&message, "Opened \"%1\".", name);
  say(message.view());
  return true;
}

bool AudioEditor::write_document(StringView requested) {
  String path(allocator());
  if (!fs_ || !path.assign(requested) || path.empty()) {
    save_abandoned();
    if (!fs_) say("There is no disk to save sounds on.");
    return false;
  }
  bool project = audioedit::is_project_name(path.view());
  audioedit::Format fmt = audioedit::Format::Wav;
  const bool exportable = audioedit::format_for_name(path.view(), &fmt);
  if (!project && !exportable) {
    if (!path.append(".tcaudio")) {
      save_abandoned();
      return false;
    }
    project = true;
  }
  ByteBuffer data(allocator());
  const audioedit::Status encoded = project ? doc_.save_project(&data) : doc_.encode(fmt, &data);
  const StringView name = name_of(path.view());
  if (encoded != audioedit::Status::Ok) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name, audioedit::status_text(encoded));
    return false;
  }
  UniquePointer<IFile> file;
  FileStatus status = fs_->open_file(path.view(), OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == FileStatus::Ok && data.size() != 0) status = file->write(0, data.view(), &written);
  if (status == FileStatus::Ok && written != data.size()) status = FileStatus::NoSpace;
  if (status == FileStatus::Ok) status = file->flush();
  file.reset();
  if (status != FileStatus::Ok) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name, file_advice(status, true));
    return false;
  }
  fs_->flush();
  String saved(allocator());
  if (!saved.assign(path.view())) [[unlikely]] {
    save_abandoned();
    return false;
  }
  name_document(saved.view());
  doc_.mark_saved();
  update_menus();
  String message(allocator());
  format_message(&message, "Saved \"%1\".", name_of(saved.view()));
  say(message.view());
  document_saved();
  return true;
}

bool AudioEditor::export_file(StringView requested, audioedit::Format format, bool selection_only, uint32_t aac_bitrate) {
  if (!fs_) {
    say("There is no disk to export sounds to.");
    return false;
  }
  String path(allocator());
  if (!normalize_path(requested, &path) || path.empty()) {
    say("Type the name of the file to export to.");
    return false;
  }
  ByteBuffer data(allocator());
  const audioedit::Status encoded = doc_.encode(format, &data, selection_only, aac_bitrate);
  const StringView name = name_of(path.view());
  if (encoded != audioedit::Status::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be exported. %2", name, audioedit::status_text(encoded));
    return false;
  }
  UniquePointer<IFile> file;
  FileStatus status = fs_->open_file(path.view(), OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == FileStatus::Ok && data.size() != 0) status = file->write(0, data.view(), &written);
  if (status == FileStatus::Ok && written != data.size()) status = FileStatus::NoSpace;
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

void AudioEditor::ask_export() {
  if (!fs_ || !manager() || doc_.empty()) return;
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kAudio, ".wav", true, &start);
  String summary(allocator());
  if (!summary.append_uint(doc_.sample_rate()) || !summary.append(" Hz, ") || !summary.append(doc_.channels() == 1 ? "mono, " : "stereo, ") ||
      !summary.append(doc_.has_selection() ? "a range is selected." : "nothing is selected.")) return;
  if (!export_dialog_.show(*manager(), start.view(), doc_.has_selection(), summary.view(), {&AudioEditor::on_export_picked, this}))
    say("The Export dialog is already open for another window.");
}

void AudioEditor::on_export_picked(void* self, Control&) {
  auto* e = static_cast<AudioEditor*>(self);
  if (e->export_dialog_.accepted())
    e->export_file(e->export_dialog_.path(), e->export_dialog_.format(), e->export_dialog_.selection_only(), e->export_dialog_.bitrate());
}

// --- Editing ----------------------------------------------------------------------------------------------------------------------------

bool AudioEditor::undo() {
  stop_playback();
  return report(doc_.undo(), "Undone.");
}

bool AudioEditor::redo() {
  stop_playback();
  return report(doc_.redo(), "Redone.");
}

bool AudioEditor::copy() {
  const audioedit::Status s = doc_.copy(&clipboard_);
  if (s != audioedit::Status::Ok) {
    say(audioedit::status_text(s));
    return false;
  }
  update_menus();
  say("Copied the selection.");
  return true;
}

bool AudioEditor::cut() {
  stop_playback();
  const audioedit::Status s = doc_.cut(&clipboard_);
  return report(s, "Cut the selection.");
}

bool AudioEditor::paste() {
  stop_playback();
  return report(doc_.paste(clipboard_), "Pasted.");
}

bool AudioEditor::erase() {
  stop_playback();
  return report(doc_.delete_selection(), "Deleted the selection.");
}

bool AudioEditor::duplicate_selection() {
  stop_playback();
  return report(doc_.duplicate_selection(), "Duplicated the selection.");
}

bool AudioEditor::trim_to_selection() {
  stop_playback();
  return report(doc_.trim_to_selection(), "Trimmed the sound to the selection.");
}

bool AudioEditor::insert_silence(uint64_t frames) {
  stop_playback();
  return report(doc_.insert_silence(frames), "Inserted silence.");
}

bool AudioEditor::amplify(int32_t percent) {
  stop_playback();
  return report(doc_.amplify(percent), percent == 100 ? "Left the volume as it was." : "Amplified the sound.");
}

bool AudioEditor::normalize(int32_t peak_percent) {
  stop_playback();
  return report(doc_.normalize(peak_percent), "Normalized the sound.");
}

bool AudioEditor::fade(bool in) {
  stop_playback();
  return report(doc_.fade(in), in ? "Faded in." : "Faded out.");
}

bool AudioEditor::reverse() {
  stop_playback();
  return report(doc_.reverse(), "Reversed the sound.");
}

bool AudioEditor::invert() {
  stop_playback();
  return report(doc_.invert(), "Inverted the sound.");
}

bool AudioEditor::silence() {
  stop_playback();
  return report(doc_.silence(), "Silenced the selection.");
}

bool AudioEditor::resample(uint32_t rate) {
  stop_playback();
  return report(doc_.resample(rate), "Changed the sample rate.");
}

void AudioEditor::select_all() {
  if (doc_.empty()) return;
  doc_.select_all();
  waveform_.invalidate();
  update_menus();
  update_time();
}

void AudioEditor::select_none() {
  if (!doc_.has_selection()) return;
  doc_.select_none();
  waveform_.invalidate();
  update_menus();
  update_time();
}

void AudioEditor::ask_value(ValueAction action, StringView title, StringView prompt, int32_t min, int32_t max, int32_t step, int32_t value,
                            StringView ok) {
  if (!manager()) return;
  value_action_ = action;
  if (!value_dialog_.show(*manager(), title, prompt, min, max, step, value, ok, {&AudioEditor::on_value_picked, this})) {
    value_action_ = ValueAction::None;
    say("The dialog is already open for another window.");
  }
}

void AudioEditor::on_value_picked(void* self, Control&) {
  auto* e = static_cast<AudioEditor*>(self);
  const ValueAction action = e->value_action_;
  e->value_action_ = ValueAction::None;
  if (!e->value_dialog_.accepted()) return;
  const int32_t value = e->value_dialog_.value();
  switch (action) {
    case ValueAction::Amplify: e->amplify(value); break;
    case ValueAction::Normalize: e->normalize(value); break;
    case ValueAction::InsertSilence: {
      const uint64_t rate = e->doc_.sample_rate() ? e->doc_.sample_rate() : 48000;
      if (static_cast<uint64_t>(value) > audioedit::Document::kMaxFrames / rate) {
        e->say("That silence is too long.");
        break;
      }
      e->insert_silence(static_cast<uint64_t>(value) * rate);
      break;
    }
    case ValueAction::Resample: e->resample(static_cast<uint32_t>(value)); break;
    case ValueAction::None: break;
  }
}

void AudioEditor::ask_value_for_menu(ValueAction action) {
  if (action == ValueAction::Amplify)
    ask_value(action, "Amplify", "Gain (%):", 0, 1000, 5, 100, "Amplify");
  else if (action == ValueAction::Normalize)
    ask_value(action, "Normalize", "Peak level (% of full scale):", 1, 100, 5, 100, "Normalize");
  else if (action == ValueAction::InsertSilence)
    ask_value(action, "Insert Silence", "Length (seconds):", 1, 3600, 1, 1, "Insert");
  else if (action == ValueAction::Resample)
    ask_value(action, "Change Sample Rate", "Sample rate (Hz):", 4000, 192000, 1000,
              static_cast<int32_t>(doc_.sample_rate()), "Change");
}

void AudioEditor::call_insert_silence(void* self, Control&) { static_cast<AudioEditor*>(self)->ask_value_for_menu(ValueAction::InsertSilence); }
void AudioEditor::call_amplify(void* self, Control&) { static_cast<AudioEditor*>(self)->ask_value_for_menu(ValueAction::Amplify); }
void AudioEditor::call_normalize(void* self, Control&) { static_cast<AudioEditor*>(self)->ask_value_for_menu(ValueAction::Normalize); }
void AudioEditor::call_resample(void* self, Control&) { static_cast<AudioEditor*>(self)->ask_value_for_menu(ValueAction::Resample); }

// --- View and playback ------------------------------------------------------------------------------------------------------------------

void AudioEditor::zoom_in() {
  waveform_.zoom_in();
  update_time();
}

void AudioEditor::zoom_out() {
  waveform_.zoom_out();
  update_time();
}

void AudioEditor::zoom_fit() {
  waveform_.zoom_to_fit();
  update_time();
}

void AudioEditor::go_start() { waveform_.set_playhead(0); update_time(); }

void AudioEditor::go_end() { waveform_.set_playhead(doc_.frames()); update_time(); }

void AudioEditor::on_waveform_changed(void* self, Control&) {
  auto* e = static_cast<AudioEditor*>(self);
  UiGuard lock(e);
  e->update_menus();
  e->update_time();
  e->update_info();
}

void AudioEditor::on_waveform_playhead(void* self, Control&) {
  auto* e = static_cast<AudioEditor*>(self);
  UiGuard lock(e);
  e->update_time();
  if (e->playing_ && e->player_) e->player_->seek(e->waveform_.playhead());
}

void AudioEditor::refresh_playback() {
  source_.reset();
  if (!mixer_) return;
  audio::StreamFormat f;
  f.sample_rate = doc_.sample_rate();
  f.channels = static_cast<uint8_t>(doc_.channels());
  f.type = audio::SampleType::S16;
  source_ = UniquePointer<audio::MemoryPcmSource>::make(allocator(), doc_.bytes(), f);
  if (!source_) return;
  if (!player_) player_ = UniquePointer<audio::AudioPlayer>::make(allocator(), *mixer_, allocator());
  if (!player_) {
    source_.reset();
    return;
  }
  if (!player_->open(source_.get())) {
    player_.reset();
    source_.reset();
  }
}

bool AudioEditor::play() {
  UiGuard lock(this);
  if (doc_.empty()) {
    say("There is no sound to play.");
    return false;
  }
  if (!mixer_) {
    say("There is no sound device to play on.");
    return false;
  }
  if (playing_) return true;
  if (waveform_.playhead() >= doc_.frames()) waveform_.set_playhead(0);
  refresh_playback();
  if (!player_) {
    say("The sound could not be played: there is no audio stream free.");
    return false;
  }
  player_->seek(waveform_.playhead());
  if (!player_->play()) {
    player_.reset();
    source_.reset();
    say("The sound could not be played.");
    return false;
  }
  player_->start_service();
  playing_ = true;
  waveform_.set_playing(true);
  update_menus();
  return true;
}

void AudioEditor::stop_playback() {
  UiGuard lock(this);
  waveform_.set_playing(false);
  if (player_) {
    player_->stop_service();
    player_->stop();
    player_->close();
    player_.reset();
  }
  source_.reset();
  if (playing_) {
    playing_ = false;
    update_menus();
  }
}

bool AudioEditor::toggle_play() {
  if (playing_) {
    stop_playback();
    return true;
  }
  return play();
}

void AudioEditor::on_waveform_tick(void* self, Control&) { static_cast<AudioEditor*>(self)->poll_playback(); }

void AudioEditor::poll_playback() {
  UiGuard lock(this);
  if (!playing_) return;
  if (!player_ || !player_->playing()) {
    stop_playback();   // (the sound reached its end)
    return;
  }
  waveform_.set_playhead(player_->position());
  waveform_.ensure_playhead_visible();
  update_time();
}

// --- State for the interface ------------------------------------------------------------------------------------------------------------

void AudioEditor::update_menus() {
  const bool has = !doc_.empty();
  const bool sel = doc_.has_selection();
  const bool clip = clipboard_.frames > 0;
  if (open_item_) open_item_->set_enabled(can_open());
  if (save_item_) save_item_->set_enabled(can_save());
  if (save_as_item_) save_as_item_->set_enabled(can_open());
  if (export_item_) export_item_->set_enabled(fs_ != nullptr && has);
  if (undo_item_) undo_item_->set_enabled(doc_.can_undo());
  if (redo_item_) redo_item_->set_enabled(doc_.can_redo());
  if (cut_item_) cut_item_->set_enabled(sel);
  if (copy_item_) copy_item_->set_enabled(sel);
  if (paste_item_) paste_item_->set_enabled(clip);
  if (delete_item_) delete_item_->set_enabled(sel);
  if (select_all_item_) select_all_item_->set_enabled(has);
  if (select_none_item_) select_none_item_->set_enabled(sel);
  if (duplicate_item_) duplicate_item_->set_enabled(sel);
  if (trim_item_) trim_item_->set_enabled(sel);
  if (insert_item_) insert_item_->set_enabled(!has || doc_.sample_rate() >= 4000);
  if (amplify_item_) amplify_item_->set_enabled(has);
  if (normalize_item_) normalize_item_->set_enabled(has);
  if (fade_in_item_) fade_in_item_->set_enabled(has);
  if (fade_out_item_) fade_out_item_->set_enabled(has);
  if (reverse_item_) reverse_item_->set_enabled(has);
  if (invert_item_) invert_item_->set_enabled(has);
  if (silence_item_) silence_item_->set_enabled(has);
  if (resample_item_) resample_item_->set_enabled(has);
  if (zoom_in_item_) zoom_in_item_->set_enabled(waveform_.zoom_level() + 1 < WaveformView::kZoomCount);
  if (zoom_out_item_) zoom_out_item_->set_enabled(waveform_.zoom_level() > 0);
  if (zoom_fit_item_) zoom_fit_item_->set_enabled(has);
  if (play_item_) {
    play_item_->set_enabled((has && mixer_ != nullptr) || playing_);
    play_item_->set_checked(playing_);
  }
  if (stop_item_) stop_item_->set_enabled(playing_);
}

void AudioEditor::update_time() {
  String now(allocator()), all(allocator()), text(allocator());
  const uint32_t rate = doc_.sample_rate() ? doc_.sample_rate() : 48000;
  if (WaveformView::format_time(rate, waveform_.playhead(), &now) && WaveformView::format_time(rate, doc_.frames(), &all) &&
      format_message(&text, "%1 / %2", now.view(), all.view()) && !text.view().equals(time_.text()))
    time_.set_text(text.view());
}

void AudioEditor::update_info() {
  String text(allocator());
  if (doc_.empty()) {
    text.append("No sound");
  } else {
    text.append_uint(doc_.sample_rate());
    text.append(" Hz, ");
    text.append(doc_.channels() == 1 ? "mono" : "stereo");
    if (doc_.has_selection()) {
      const uint64_t frames = doc_.selection_frames();
      text.append(", selection ");
      text.append_uint(frames * 1000 / (doc_.sample_rate() ? doc_.sample_rate() : 48000));
      text.append(" ms");
    } else {
      text.append(", ");
      text.append_uint(doc_.frames() * 1000 / (doc_.sample_rate() ? doc_.sample_rate() : 48000));
      text.append(" ms");
    }
  }
  if (!text.view().equals(info_.text())) info_.set_text(text.view());
}

// --- Menu and key handlers --------------------------------------------------------------------------------------------------------------

void AudioEditor::call_new(void* self, Control&) { static_cast<AudioEditor*>(self)->new_document(); }
void AudioEditor::call_open(void* self, Control&) { static_cast<AudioEditor*>(self)->ask_open(); }
void AudioEditor::call_save(void* self, Control&) {
  auto* e = static_cast<AudioEditor*>(self);
  if (e->can_save()) e->save_file();
}
void AudioEditor::call_save_as(void* self, Control&) { static_cast<AudioEditor*>(self)->ask_save_as(); }
void AudioEditor::call_export(void* self, Control&) { static_cast<AudioEditor*>(self)->ask_export(); }
void AudioEditor::call_exit(void* self, Control&) { static_cast<AudioEditor*>(self)->exit_requested(); }
void AudioEditor::call_undo(void* self, Control&) { static_cast<AudioEditor*>(self)->undo(); }
void AudioEditor::call_redo(void* self, Control&) { static_cast<AudioEditor*>(self)->redo(); }
void AudioEditor::call_cut(void* self, Control&) { static_cast<AudioEditor*>(self)->cut(); }
void AudioEditor::call_copy(void* self, Control&) { static_cast<AudioEditor*>(self)->copy(); }
void AudioEditor::call_paste(void* self, Control&) { static_cast<AudioEditor*>(self)->paste(); }
void AudioEditor::call_delete(void* self, Control&) { static_cast<AudioEditor*>(self)->erase(); }
void AudioEditor::call_select_all(void* self, Control&) { static_cast<AudioEditor*>(self)->select_all(); }
void AudioEditor::call_select_none(void* self, Control&) { static_cast<AudioEditor*>(self)->select_none(); }
void AudioEditor::call_duplicate(void* self, Control&) { static_cast<AudioEditor*>(self)->duplicate_selection(); }
void AudioEditor::call_trim(void* self, Control&) { static_cast<AudioEditor*>(self)->trim_to_selection(); }
void AudioEditor::call_fade_in(void* self, Control&) { static_cast<AudioEditor*>(self)->fade(true); }
void AudioEditor::call_fade_out(void* self, Control&) { static_cast<AudioEditor*>(self)->fade(false); }
void AudioEditor::call_reverse(void* self, Control&) { static_cast<AudioEditor*>(self)->reverse(); }
void AudioEditor::call_invert(void* self, Control&) { static_cast<AudioEditor*>(self)->invert(); }
void AudioEditor::call_silence(void* self, Control&) { static_cast<AudioEditor*>(self)->silence(); }
void AudioEditor::call_zoom_in(void* self, Control&) { static_cast<AudioEditor*>(self)->zoom_in(); }
void AudioEditor::call_zoom_out(void* self, Control&) { static_cast<AudioEditor*>(self)->zoom_out(); }
void AudioEditor::call_zoom_fit(void* self, Control&) { static_cast<AudioEditor*>(self)->zoom_fit(); }
void AudioEditor::call_go_start(void* self, Control&) { static_cast<AudioEditor*>(self)->go_start(); }
void AudioEditor::call_go_end(void* self, Control&) { static_cast<AudioEditor*>(self)->go_end(); }
void AudioEditor::call_play(void* self, Control&) { static_cast<AudioEditor*>(self)->toggle_play(); }
void AudioEditor::call_stop(void* self, Control&) { static_cast<AudioEditor*>(self)->stop_playback(); }
void AudioEditor::call_about(void* self, Control&) {
  static_cast<AudioEditor*>(self)->show_about(
      "Audio Editor records nothing, but it edits sounds: open WAV, AIFF, AU, FLAC, Ogg FLAC, Ogg Vorbis, Ogg Opus, MP3, AAC, M4A/MP4, "
      "WebM, WavPack, TTA, QOA, CAF, Ogg Speex or ALAC files (and its own .tcaudio projects), select a range in the waveform, cut, copy, paste, trim, "
      "amplify, normalize, fade, reverse, invert, silence or change the sample rate, play it, and save or export it as .tcaudio, WAV, AIFF, "
      "AU, FLAC, Ogg FLAC, AAC, MP3, Ogg Vorbis, Ogg Opus, WavPack, TTA, QOA, CAF, Ogg Speex or ALAC.");
}

void AudioEditor::on_menu_opening(void* self, Control&) { static_cast<AudioEditor*>(self)->update_menus(); }

bool AudioEditor::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  const bool ctrl = (args.modifiers & hardware::modifier::kControl) != 0;
  if (ctrl) {
    switch (args.usage) {
      case key::kA + 13: new_document(); return true;   // N
      case key::kA + 14: ask_open(); return true;       // O
      case key::kA + 18:                                // S
        if ((args.modifiers & hardware::modifier::kShift) || !can_save()) ask_save_as();
        else save_file();
        return true;
      case key::kA + 4: ask_export(); return true;      // E
      case key::kA + 25: undo(); return true;           // Z
      case key::kA + 24: redo(); return true;           // Y
      case key::kA + 23: cut(); return true;            // X
      case key::kA + 2: copy(); return true;            // C
      case key::kA + 21: paste(); return true;          // V
      case key::kA: select_all(); return true;          // A
      case key::kA + 3: duplicate_selection(); return true;   // D
      case 0x2E: zoom_in(); return true;                // =
      case 0x2D: zoom_out(); return true;               // -
      case 0x27: zoom_fit(); return true;               // 0
      default: break;
    }
    return false;
  }
  if (!args.modifiers) {
    switch (args.usage) {
      case key::kSpace: toggle_play(); return true;
      case key::kDelete: erase(); return true;
      case key::kEscape: select_none(); return true;
      case 0x4A: go_start(); return true;   // Home
      case 0x4D: go_end(); return true;     // End
      case key::kF1 + 5:
        if (Window* w = window()) w->set_focus(&waveform_);
        return true;
      default: break;
    }
  }
  return Frame::on_key(args);
}

}  // namespace desktop
