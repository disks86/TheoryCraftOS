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

// Audio Editor: a kernel-mode waveform sound editor in the manner of Audacity (docs/AudioEditor.md). File > Open reads every sound
// format the media decoders know (WAV, AIFF, AU, FLAC, Ogg Vorbis, Ogg Opus, MP3, AAC, M4A/MP4, WebM) and the editor's own .tcaudio
// project. The window shows the waveform (gui::WaveformView): click to place the cursor, drag to select, zoom in and out, play through
// the sound mixer. Edit cuts, copies, pastes, deletes, duplicates, trims and inserts silence; Effect amplifies, normalizes, fades, reverses,
// inverts, silences and changes the sample rate; every change is undoable. Save writes the .tcaudio project; Export writes WAV, AIFF, AU,
// FLAC or AAC. Menus and shortcuts follow the keyboard rules, and the title is "Name - Audio Editor".
#pragma once
#include "Audio/AudioMixer.hpp"
#include "Audio/AudioPlayer.hpp"
#include "AudioEditor/Document.hpp"
#include "Desktop/AudioEditorDialogs.hpp"
#include "Desktop/DocumentFrame.hpp"
#include "Desktop/FileDialog.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/WaveformView.hpp"

namespace desktop {

class AudioEditor : public DocumentFrame {
 public:
  static constexpr uint64_t kMaxFileBytes = 512ull * 1024 * 1024;

  explicit AudioEditor(allocators::IAllocator& allocator);
  ~AudioEditor();

  void set_file_system(filesystem::IFileSystem* fs);
  void set_file_dialog(FileDialog* dialog) { dialog_ = dialog; }
  // The machine's sound mixer (nullptr: playback is silent and Play is disabled). It must outlive the editor.
  void set_media_services(audio::AudioMixer* mixer);

  static bool is_audio_name(StringView path) { return audioedit::is_audio_name(path); }
  static bool is_project_name(StringView path) { return audioedit::is_project_name(path); }

  // --- Files
  bool new_document();
  bool open_file(StringView path);
  bool save_file(StringView path = StringView());
  void ask_open();
  void ask_save_as();
  void ask_export();
  // Writes the sound (or the selection) to `path` in an exportable format. Runs at once and says what happened.
  bool export_file(StringView path, audioedit::Format format, bool selection_only, uint32_t aac_bitrate = 0);

  // --- Editing
  bool undo();
  bool redo();
  bool cut();
  bool copy();
  bool paste();
  bool erase();
  bool duplicate_selection();
  bool trim_to_selection();
  bool insert_silence(uint64_t frames);
  bool amplify(int32_t percent);
  bool normalize(int32_t peak_percent);
  bool fade(bool in);
  bool reverse();
  bool invert();
  bool silence();
  bool resample(uint32_t rate);
  void select_all();
  void select_none();

  // --- The view and the sound
  void zoom_in();
  void zoom_out();
  void zoom_fit();
  void go_start();
  void go_end();
  bool toggle_play();
  bool play();
  void stop_playback();
  bool playing() const { return playing_; }

  audioedit::Document& document() { return doc_; }
  const audioedit::Document& document() const { return doc_; }
  gui::WaveformView& waveform() { return waveform_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::Label& status_label() { return status_; }
  gui::Label& time_label() { return time_; }
  gui::Label& info_label() { return info_; }
  ExportAudioDialog& export_dialog() { return export_dialog_; }
  AudioValueDialog& value_dialog() { return value_dialog_; }
  bool modified() const { return doc_.modified(); }

  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return fs_ && audioedit::is_audio_name(text); }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override { open_file(text); }
  bool on_key(const gui::KeyArgs& args) override;
  gui::Control* initial_focus() override { return &waveform_; }

 protected:
  bool document_modified() const override { return doc_.modified(); }
  bool save_document() override { return save_file(); }
  void carry_out(Next next, StringView path) override;
  void say(StringView text) override { status_.set_text(text); }

 private:
  enum class ValueAction : uint8_t { None, Amplify, Normalize, InsertSilence, Resample };

  static void call_new(void* self, gui::Control&);
  static void call_open(void* self, gui::Control&);
  static void call_save(void* self, gui::Control&);
  static void call_save_as(void* self, gui::Control&);
  static void call_export(void* self, gui::Control&);
  static void call_exit(void* self, gui::Control&);
  static void call_undo(void* self, gui::Control&);
  static void call_redo(void* self, gui::Control&);
  static void call_cut(void* self, gui::Control&);
  static void call_copy(void* self, gui::Control&);
  static void call_paste(void* self, gui::Control&);
  static void call_delete(void* self, gui::Control&);
  static void call_select_all(void* self, gui::Control&);
  static void call_select_none(void* self, gui::Control&);
  static void call_duplicate(void* self, gui::Control&);
  static void call_trim(void* self, gui::Control&);
  static void call_insert_silence(void* self, gui::Control&);
  static void call_amplify(void* self, gui::Control&);
  static void call_normalize(void* self, gui::Control&);
  static void call_fade_in(void* self, gui::Control&);
  static void call_fade_out(void* self, gui::Control&);
  static void call_reverse(void* self, gui::Control&);
  static void call_invert(void* self, gui::Control&);
  static void call_silence(void* self, gui::Control&);
  static void call_resample(void* self, gui::Control&);
  static void call_zoom_in(void* self, gui::Control&);
  static void call_zoom_out(void* self, gui::Control&);
  static void call_zoom_fit(void* self, gui::Control&);
  static void call_go_start(void* self, gui::Control&);
  static void call_go_end(void* self, gui::Control&);
  static void call_play(void* self, gui::Control&);
  static void call_stop(void* self, gui::Control&);
  static void call_about(void* self, gui::Control&);
  static void on_open_picked(void* self, gui::Control&);
  static void on_save_picked(void* self, gui::Control&);
  static void on_export_picked(void* self, gui::Control&);
  static void on_value_picked(void* self, gui::Control&);
  static void on_menu_opening(void* self, gui::Control&);
  static void on_waveform_changed(void* self, gui::Control&);
  static void on_waveform_playhead(void* self, gui::Control&);
  static void on_waveform_tick(void* self, gui::Control&);
  void poll_playback();

  bool start_new();
  void show_open_dialog();
  bool read_document(StringView path);
  bool write_document(StringView path);
  void ask_value(ValueAction action, StringView title, StringView prompt, int32_t min, int32_t max, int32_t step, int32_t value, StringView ok);
  void ask_value_for_menu(ValueAction action);
  void document_changed();
  bool report(audioedit::Status status, StringView done);
  void update_menus();
  void update_time();
  void update_info();
  void refresh_playback();
  bool can_open() const { return dialog_ != nullptr && fs_ != nullptr; }
  bool can_save() const { return fs_ != nullptr && (!path().empty() || dialog_ != nullptr); }

  audioedit::Document doc_;
  audioedit::Clipboard clipboard_;
  gui::MenuBar menu_;
  gui::WaveformView waveform_;
  gui::Panel status_bar_;
  gui::Label status_, time_, info_;
  ExportAudioDialog export_dialog_;
  AudioValueDialog value_dialog_;
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  audio::AudioMixer* mixer_ = nullptr;
  UniquePointer<audio::MemoryPcmSource> source_;
  UniquePointer<audio::AudioPlayer> player_;
  bool playing_ = false;
  ValueAction value_action_ = ValueAction::None;
  gui::MenuItem *open_item_ = nullptr, *save_item_ = nullptr, *save_as_item_ = nullptr, *export_item_ = nullptr;
  gui::MenuItem *undo_item_ = nullptr, *redo_item_ = nullptr, *cut_item_ = nullptr, *copy_item_ = nullptr, *paste_item_ = nullptr;
  gui::MenuItem *delete_item_ = nullptr, *select_all_item_ = nullptr, *select_none_item_ = nullptr;
  gui::MenuItem *duplicate_item_ = nullptr, *trim_item_ = nullptr, *insert_item_ = nullptr;
  gui::MenuItem *amplify_item_ = nullptr, *normalize_item_ = nullptr, *fade_in_item_ = nullptr, *fade_out_item_ = nullptr;
  gui::MenuItem *reverse_item_ = nullptr, *invert_item_ = nullptr, *silence_item_ = nullptr, *resample_item_ = nullptr;
  gui::MenuItem *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr, *zoom_fit_item_ = nullptr;
  gui::MenuItem *play_item_ = nullptr, *stop_item_ = nullptr;
};

}  // namespace desktop
