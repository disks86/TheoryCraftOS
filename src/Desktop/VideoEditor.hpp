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

// Video Editor: cuts video, sound, pictures, colours and titles together on a timeline and exports the result as an MP4 video (or a WAV
// sound). The project (VideoEditor/Project.hpp) is a .tcvideo file; Kdenlive projects (.kdenlive, and MLT's .mlt) are opened and saved
// too (VideoEditor/Kdenlive.hpp). See docs/VideoEditor.md.
//
// The window has the media bin on the left (the files and titles the project uses: drag one onto a track, or press Enter on it to put it
// at the playhead), the monitor in the middle (the frame at the playhead, and the project playing with its sound), the properties of the
// selected clip on the right, and the timeline (gui::TimelineView) along the bottom. Every command is in the menus with its shortcut; the
// tool bar repeats the common ones. F6 moves the keyboard between the bin, the timeline and the properties.
//
// Playback and export run on threads of their own, each with its own copy of the project and its own renderer, so the window stays
// responsive: the player leaves its newest frame in a mailbox that the monitor takes as it is drawn, and the export reports its progress
// in the status bar (File > Stop Export ends it).
#pragma once
#include "Audio/AudioMixer.hpp"
#include "Desktop/ColorDialog.hpp"
#include "Desktop/DocumentFrame.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/VideoEditorDialogs.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ProgressBar.hpp"
#include "Gui/Controls/ScrollPanel.hpp"
#include "Gui/Controls/TimelineView.hpp"
#include "Gui/Controls/ToolButton.hpp"
#include "Gui/Controls/VideoMonitor.hpp"
#include "Kernel/Sync.hpp"
#include "VideoEditor/Export.hpp"
#include "VideoEditor/Media.hpp"
#include "VideoEditor/Render.hpp"

namespace desktop {

class VideoEditor : public DocumentFrame {
 public:
  static constexpr uint64_t kMaxFileBytes = 64ull * 1024 * 1024;   // a project file (it holds no media, only their names)
  static constexpr uint32_t kToolCount = 9;
  static constexpr uint32_t kPropertyCount = 13;                    // the number boxes of the properties panel
  static constexpr int32_t kTimelineHeight = 240;
  static constexpr uint64_t kPlayAheadUs = 150000;                  // sound queued ahead of the picture while playing

  explicit VideoEditor(allocators::IAllocator& allocator);
  ~VideoEditor();

  void set_file_system(filesystem::IFileSystem* fs);
  void set_file_dialog(FileDialog* dialog) {
    dialog_ = dialog;
    export_dialog_.set_file_dialog(dialog);
  }
  void set_color_dialog(ColorDialog* dialog) {
    color_dialog_ = dialog;
    title_dialog_.set_color_dialog(dialog);
  }
  void set_clock(const uint64_t* now_us) {
    timeline_.set_clock(now_us);
    bin_.set_clock(now_us);
  }
  // The machine's sound mixer (nullptr: playback is silent), video codecs and clock (nullptr: video files cannot be read, and without a
  // clock nothing plays). They must outlive the editor.
  void set_media_services(audio::AudioMixer* mixer, hardware::SystemVideoCodecs* codecs, const hardware::IClock* clock);

  // True for the names of the files this application opens (.tcvideo, .kdenlive, .mlt).
  static bool is_project_name(StringView path);
  // True for media files a project can use (the bin takes them when they are dropped or opened).
  static bool is_media_name(StringView path);
  bool new_project();
  bool open_file(StringView path);
  bool save_file(StringView path = StringView());
  void ask_open();
  void ask_save_as();
  void ask_media();
  void ask_export();
  // Adds a media file to the bin (and returns its id; 0 if it could not be added).
  uint32_t add_media_file(StringView path);
  // Puts a bin item on the timeline at the playhead: on the current track if it fits there, otherwise on the first track of its kind with room.
  bool insert_media(uint32_t media);
  // Exports the project (or its zone) to `path` with `settings`. Runs on a thread of its own (at once, without threads: the tests).
  bool start_export(StringView path, const videoedit::ExportSettings& settings, bool zone);
  void stop_export();
  bool exporting() const { return __atomic_load_n(&export_running_, __ATOMIC_ACQUIRE); }

  // --- Playback
  bool playing() const { return playing_; }
  void play();
  void pause();
  void toggle_play() { playing_ ? pause() : play(); }
  // Takes the newest frame the player made (the monitor does this as it is drawn). Returns false once playback has ended.
  bool pull_playback();
  // Moves the playhead (and shows that frame).
  void go_to(int64_t frame);

  bool modified() const { return project_.modified(); }
  const videoedit::Project& project() const { return project_; }
  videoedit::Project& project_for_test() { return project_; }
  gui::TimelineView& timeline() { return timeline_; }
  gui::VideoMonitor& monitor() { return monitor_; }
  gui::ListView& bin() { return bin_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::Label& status_label() { return status_; }
  gui::Label& time_label() { return time_; }
  gui::ProgressBar& progress() { return progress_; }
  gui::ToolButton& tool(uint32_t index) { return *tools_[index % kToolCount]; }
  gui::ToolButton& tool(gui::ToolGlyph icon);
  gui::SpinBox& property(uint32_t index) { return *properties_[index % kPropertyCount]; }
  gui::DropDown& transition_box() { return transition_; }
  gui::CheckBox& mute_box() { return mute_; }
  ExportVideoDialog& export_dialog() { return export_dialog_; }
  VideoTitleDialog& title_dialog() { return title_dialog_; }
  gui::ContextMenu& clip_menu() { return clip_menu_; }
  gui::ContextMenu& bin_menu() { return bin_menu_; }
  const graphics::Surface& preview() const { return preview_; }
  // The number of frames the last export wrote, and how it ended.
  int64_t exported_frames() const { return export_done_frames_; }
  videoedit::ExportStatus export_status() const { return export_result_; }

  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return fs_ && !text.empty() && text[0] == '/'; }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override;
  bool on_key(const gui::KeyArgs& args) override;
  gui::Control* initial_focus() override { return &timeline_; }
  void layout() override;

 protected:
  bool document_modified() const override { return project_.modified(); }
  bool save_document() override { return save_file(); }
  void carry_out(Next next, StringView path) override;
  void say(StringView text) override { status_.set_text(text); }
  // The window does not close while an export runs: it would end the export (File > Stop Export does that on purpose).
  bool close_requested() override;

 private:
  // The project's media files, read through the file system.
  class Files final : public videoedit::IMediaFiles {
   public:
    explicit Files(allocators::IAllocator& allocator) : allocator_(allocator) {}
    void set_file_system(filesystem::IFileSystem* fs) { fs_ = fs; }
    UniquePointer<media::IByteSource> open(StringView path) override;

   private:
    allocators::IAllocator& allocator_;
    filesystem::IFileSystem* fs_ = nullptr;
  };
  // A file being written, as the sink of an export.
  class FileSink final : public media::IByteSink {
   public:
    explicit FileSink(UniquePointer<filesystem::IFile> file) : file_(static_cast<UniquePointer<filesystem::IFile>&&>(file)) {}
    bool write(uint64_t offset, ConstByteView data) override;
    filesystem::IFile& file() { return *file_; }

   private:
    UniquePointer<filesystem::IFile> file_;
  };
  // What the player thread works with: its own copy of the project and renderer, the sound stream, and the frame it made last.
  struct Player;
  struct ExportJob;
  // A clip copied with Copy or Cut.
  struct CopiedClip {
    bool valid = false;
    uint32_t media = 0;
    int64_t in = 0, length = 0;
    uint16_t speed = 100;
    bool muted = false;
    videoedit::Effects fx;
    videoedit::TransitionKind transition = videoedit::TransitionKind::Dissolve;
    int64_t transition_frames = 0;
  };
  // Where the Edit menu's commands go: the control the keyboard is in.
  enum class Target : uint8_t { Timeline, Bin, Other };

  template <void (VideoEditor::*Method)()>
  static void call(void* self, gui::Control&) { (static_cast<VideoEditor*>(self)->*Method)(); }
  template <uint32_t Index>
  static void on_tool(void* self, gui::Control&) { static_cast<VideoEditor*>(self)->tool_clicked(Index); }
  static void on_open_picked(void* self, gui::Control&);
  static void on_save_picked(void* self, gui::Control&);
  static void on_media_picked(void* self, gui::Control&);
  static void on_export_picked(void* self, gui::Control&);
  static void on_color_picked(void* self, gui::Control&);
  static void on_title_done(void* self, gui::Control&);
  static bool bin_drag(void* self, int32_t item, String* text);
  static void player_main(void* self);
  static void export_main(void* self);

  void start_new();
  void show_open_dialog();
  bool read_document(StringView path);
  bool write_document(StringView path);
  void rebuild_services();
  void tool_clicked(uint32_t index);
  Target target() const;
  void focus_timeline();
  // The project changed (an edit, undo, another file): the views and the monitor follow.
  void project_changed();
  void refresh_bin();
  void sync_properties();
  void property_changed();
  void transition_picked();
  void mute_toggled();
  void render_preview();
  bool ensure_preview_size();
  void update_menus();
  void update_bin_menu();
  void update_clip_menu();
  void update_tools();
  void update_time();
  void tool_hint();
  void failed();          // the timeline's change was refused
  void timeline_edited();
  void timeline_moved();  // the playhead moved
  void timeline_selected();
  void timeline_activated();
  void bin_activated();
  void bin_renamed();
  void report(videoedit::Status status, const char* done);
  uint32_t selected_media() const;
  const videoedit::Clip* selected_clip() const;
  void stop_player();
  void pull_playback_now() { static_cast<void>(pull_playback()); }
  void export_finished();
  void about();
  void exit_now() { exit_requested(); }
  void save_now() { static_cast<void>(save_file()); }
  void new_now() { static_cast<void>(new_project()); }
  void undo();
  void redo();
  void cut();
  void copy();
  void paste();
  void erase();
  void ripple_erase();
  void zoom_in();
  void zoom_out();
  void zoom_fit();
  void toggle_snap();
  void toggle_tool_bar();
  void toggle_status_bar();
  void toggle_properties();
  void new_color();
  void new_title();
  void edit_title();
  void rename_media();
  void remove_media();
  void insert_selected_media();
  void split();
  void detach_audio();
  void toggle_clip_mute();
  void close_gap();
  void nudge_left() { timeline_.nudge_selected(-1); }
  void nudge_right() { timeline_.nudge_selected(1); }
  void clip_up() { timeline_.move_selected_to_track(-1); }
  void clip_down() { timeline_.move_selected_to_track(1); }
  void clip_properties();
  void play_now() { toggle_play(); }
  void go_start() { go_to(0); }
  void go_end() { go_to(project_.duration()); }
  void frame_back() { go_to(timeline_.playhead() - 1); }
  void frame_on() { go_to(timeline_.playhead() + 1); }
  void set_in();
  void set_out();
  void clear_zone();
  void add_guide();
  void remove_guide();
  void previous_guide() { go_to(timeline_.previous_guide(timeline_.playhead())); }
  void next_guide() { go_to(timeline_.next_guide(timeline_.playhead())); }
  void add_video_track() { add_track(videoedit::TrackKind::Video); }
  void add_audio_track() { add_track(videoedit::TrackKind::Audio); }
  void add_track(videoedit::TrackKind kind);
  void remove_track();
  void toggle_track_mute() { toggle_track(0); }
  void toggle_track_hide() { toggle_track(1); }
  void toggle_track_lock() { toggle_track(2); }
  void toggle_track(uint32_t which);
  void stop_export_now() { stop_export(); }
  template <uint32_t Index>
  void size_preset() { set_size(Index); }
  template <uint32_t Index>
  void rate_preset() { set_rate(Index); }
  void set_size(uint32_t index);
  void set_rate(uint32_t index);
  void set_settings(const videoedit::ProjectSettings& settings);
  bool can_open() const { return dialog_ && fs_; }
  bool can_save() const { return fs_ && (!path().empty() || dialog_); }

  videoedit::Project project_;
  String last_report_;   // what was last said of a Kdenlive project's differences (not said again at every save)
  Files files_;
  videoedit::MediaServices services_;
  audio::AudioMixer* mixer_ = nullptr;
  UniquePointer<videoedit::Renderer> renderer_;   // draws the monitor's frame (on the window's threads)
  gui::MenuBar menu_;
  gui::Panel tool_bar_;
  gui::Label gap1_, gap2_, gap3_;
  gui::ToolButton add_media_, split_, start_, back_, play_, on_, end_, export_, open_;
  gui::ToolButton* tools_[kToolCount];
  gui::Panel status_bar_;
  gui::Label status_, time_;
  gui::ProgressBar progress_;
  gui::Panel upper_;
  gui::Panel bin_panel_;
  gui::Label bin_label_;
  gui::ListView bin_;
  gui::ContextMenu bin_menu_;
  gui::MenuItem *bin_insert_item_ = nullptr, *bin_rename_item_ = nullptr, *bin_remove_item_ = nullptr, *bin_title_item_ = nullptr;
  gui::Panel props_panel_;
  gui::Label props_label_;
  gui::ScrollPanel props_column_;     // (scrolls when the window is too low for all the rows)
  DialogRow* rows_[kPropertyCount + 2] = {};
  List<UniquePointer<DialogRow>> row_store_;
  gui::SpinBox opacity_, brightness_, contrast_, saturation_, scale_, offset_x_, offset_y_, volume_, fade_in_, fade_out_, speed_, transition_length_, position_;
  gui::SpinBox* properties_[kPropertyCount];
  gui::DropDown transition_;
  gui::CheckBox mute_;
  gui::VideoMonitor monitor_;
  gui::TimelineView timeline_;
  gui::ContextMenu clip_menu_;
  gui::MenuItem *clip_split_item_ = nullptr, *clip_detach_item_ = nullptr, *clip_mute_item_ = nullptr, *clip_delete_item_ = nullptr, *clip_properties_item_ = nullptr;
  ExportVideoDialog export_dialog_;
  VideoTitleDialog title_dialog_;
  gui::MenuItem *open_item_ = nullptr, *save_item_ = nullptr, *save_as_item_ = nullptr, *export_item_ = nullptr, *stop_export_item_ = nullptr;
  gui::MenuItem *undo_item_ = nullptr, *redo_item_ = nullptr, *cut_item_ = nullptr, *copy_item_ = nullptr, *paste_item_ = nullptr, *delete_item_ = nullptr, *ripple_item_ = nullptr;
  gui::MenuItem *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr, *snap_item_ = nullptr, *tool_bar_item_ = nullptr, *status_bar_item_ = nullptr, *properties_item_ = nullptr;
  gui::MenuItem *add_media_item_ = nullptr, *color_item_ = nullptr, *edit_title_item_ = nullptr, *rename_item_ = nullptr, *remove_media_item_ = nullptr, *insert_item_ = nullptr;
  gui::MenuItem *split_item_ = nullptr, *detach_item_ = nullptr, *mute_item_ = nullptr, *gap_item_ = nullptr, *left_item_ = nullptr, *right_item_ = nullptr;
  gui::MenuItem *up_item_ = nullptr, *down_item_ = nullptr, *clip_props_item_ = nullptr;
  gui::MenuItem *play_item_ = nullptr, *clear_zone_item_ = nullptr, *remove_guide_item_ = nullptr, *remove_track_item_ = nullptr;
  gui::MenuItem *track_mute_item_ = nullptr, *track_hide_item_ = nullptr, *track_lock_item_ = nullptr;
  gui::MenuItem *size_items_[5] = {}, *rate_items_[8] = {};
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  ColorDialog* color_dialog_ = nullptr;
  uint32_t editing_title_ = 0;          // the title item the Title dialog is open for (0: a new one)
  CopiedClip copied_;
  bool welcome_ = false, hinting_ = false, syncing_ = false;
  bool tool_bar_shown_ = true, status_bar_shown_ = true, properties_shown_ = true;
  // The monitor's frame.
  List<uint32_t> preview_pixels_;
  graphics::Surface preview_;
  uint64_t preview_revision_ = 0;
  int64_t preview_frame_ = -1;
  // Playback.
  bool playing_ = false;
  UniquePointer<Player> player_;
  kernel::Thread* player_thread_ = nullptr;
  // Export.
  UniquePointer<ExportJob> export_job_;
  kernel::Thread* export_thread_ = nullptr;
  bool export_running_ = false;         // (atomic: the thread clears it when it ends)
  bool export_stop_ = false;            // (atomic)
  int64_t export_done_frames_ = 0;
  videoedit::ExportStatus export_result_ = videoedit::ExportStatus::Ok;
};

}  // namespace desktop
