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

#include "Desktop/VideoEditor.hpp"

#include "Desktop/FileByteSource.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/ByteText.hpp"
#include "Utility/Move.hpp"
#include "VideoEditor/Kdenlive.hpp"

namespace desktop {

using namespace gui;
using filesystem::IFile;
using filesystem::OpenMode;
using videoedit::Clip;
using videoedit::Effects;
using videoedit::ExportSettings;
using videoedit::ExportStatus;
using videoedit::MediaItem;
using videoedit::MediaKind;
using videoedit::Project;
using videoedit::ProjectSettings;
using videoedit::Status;
using videoedit::Track;
using videoedit::TrackKind;
using videoedit::TransitionKind;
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

bool has_extension(StringView path, StringView extension) {
  if (path.size() <= extension.size()) return false;
  const StringView tail = path.substr(path.size() - extension.size());
  for (uint64_t i = 0; i < extension.size(); ++i) {
    const char c = tail[i];
    if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != extension[i]) return false;
  }
  return true;
}

constexpr StringView kMediaExtensions[] = {".mp4", ".m4v", ".mov", ".3gp", ".3g2", ".f4v", ".mkv", ".webm", ".avi", ".y4m", ".ivf", ".mpg", ".mpeg", ".mpe", ".ts", ".m2ts", ".mts", ".vob", ".ogv", ".ogm",
                                           ".flv", ".m2v", ".m1v", ".mpv", ".h264", ".264",
                                           ".wav", ".mp3", ".flac", ".ogg", ".opus", ".m4a", ".aac", ".aif", ".aiff",
                                           ".png", ".jpg", ".jpeg", ".bmp", ".gif", ".qoi", ".tga", ".tif", ".tiff", ".webp", ".ppm", ".pnm"};

// (Saving picks the format by the name: a .kdenlive or .mlt name is written as a Kdenlive project, any other as the editor's own.)
const FileDialog::Filter kFilters[] = {{"Video Projects", "tcvideo;kdenlive;mlt"},
                                       {"Video Editor Projects", "tcvideo"},
                                       {"Kdenlive Projects", "kdenlive"},
                                       {"MLT Projects", "mlt"},
                                       {"All Files", "*"}};
constexpr uint32_t kFilterCount = sizeof(kFilters) / sizeof(kFilters[0]);

// The folder a document is in (relative media paths of a Kdenlive project go from there).
StringView folder_of(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? StringView() : slash == 0 ? path.first(1) : path.first(slash);
}
const FileDialog::Filter kMediaFilters[] = {{"Videos, Sounds and Pictures",
                                             "mp4;m4v;mov;3gp;3g2;f4v;mkv;webm;avi;y4m;ivf;mpg;mpeg;mpe;ts;m2ts;mts;vob;ogv;ogm;flv;m2v;m1v;mpv;h264;264;wav;mp3;flac;ogg;opus;m4a;aac;aif;aiff;png;jpg;jpeg;bmp;gif;qoi;tga;tif;tiff;webp;ppm;pnm"},
                                            {"Videos", "mp4;m4v;mov;3gp;3g2;f4v;mkv;webm;avi;y4m;ivf;mpg;mpeg;mpe;ts;m2ts;mts;vob;ogv;ogm;flv;m2v;m1v;mpv;h264;264"},
                                            {"Sounds", "wav;mp3;flac;ogg;opus;m4a;aac;aif;aiff"},
                                            {"Pictures", "png;jpg;jpeg;bmp;gif;qoi;tga;tif;tiff;webp;ppm;pnm"},
                                            {"All Files", "*"}};

struct SizePreset {
  uint32_t width, height;
  const char* name;
};
constexpr SizePreset kSizes[] = {{1280, 720, "1280 x 720 (HD)"}, {1920, 1080, "1920 x 1080 (Full HD)"}, {3840, 2160, "3840 x 2160 (4K)"},
                                 {1080, 1920, "1080 x 1920 (Upright)"}, {1080, 1080, "1080 x 1080 (Square)"}};
struct RatePreset {
  uint32_t num, den;
  const char* name;
};
constexpr RatePreset kRates[] = {{24, 1, "24 Frames a Second"}, {25, 1, "25 Frames a Second"}, {30, 1, "30 Frames a Second"}, {50, 1, "50 Frames a Second"},
                                 {60, 1, "60 Frames a Second"}, {24000, 1001, "23.976 Frames a Second"}, {30000, 1001, "29.97 Frames a Second"},
                                 {60000, 1001, "59.94 Frames a Second"}};
constexpr uint32_t kSizeCount = sizeof(kSizes) / sizeof(kSizes[0]), kRateCount = sizeof(kRates) / sizeof(kRates[0]);
static_assert(kSizeCount == 5 && kRateCount == 8, "the menu items are kept in arrays of these sizes");

// The transitions the properties offer: "None", then videoedit::TransitionKind in order.
constexpr uint32_t kTransitionChoices = static_cast<uint32_t>(TransitionKind::kCount) + 1;

// Whether `c` is `ancestor` or inside it.
bool inside(const Control* ancestor, const Control* c) {
  for (; c; c = c->parent())
    if (c == ancestor) return true;
  return false;
}

uint32_t g_projects = 0;   // numbers the new projects: "Project 1", "Project 2"...

// What a refused change means, for the status bar.
const char* refusal(Status status) {
  switch (status) {
    case Status::Overlap: return "The clip does not fit there: another clip is in the way.";
    case Status::Locked: return "That track is locked. Unlock it first (Timeline > Lock Track).";
    case Status::OutOfRange: return "That goes beyond what the clip's media has, or before the start of the timeline.";
    case Status::WrongTrack: return "Pictures go on video tracks and sounds on audio tracks: that track is the other kind.";
    case Status::NotFound: return "That clip or track is no longer there.";
    case Status::OutOfMemory: return "There is not enough memory for that. Close something you do not need and try again.";
    default: return "That change could not be made.";
  }
}

}  // namespace

// --- The player and the export ----------------------------------------------------------------------------------------------------------

struct VideoEditor::Player {
  Player(allocators::IAllocator& allocator, const videoedit::MediaServices& services)
      : project(allocator), renderer(allocator, services), canvas(allocator), shared(allocator), sound(allocator) {}
  videoedit::Project project;
  videoedit::Renderer renderer;
  SharedPointer<audio::AudioStream> stream;
  const hardware::IClock* clock = nullptr;
  int64_t start = 0, end = 0, last = -1;
  uint64_t start_us = 0;
  int64_t next_sample = 0, first_sample = 0;
  uint32_t width = 0, height = 0;
  List<uint32_t> canvas;      // the frame being drawn (the player's own)
  kernel::Mutex mutex;        // guards shared, shared_frame and fresh
  List<uint32_t> shared;      // the newest frame, for the window
  int64_t shared_frame = -1;
  bool fresh = false;
  bool done = false, stop = false;   // (atomic)
  List<int16_t> sound;

  // One round of playing: the sound queued ahead, the frame of this moment drawn. False once the end is reached.
  bool step() {
    const int64_t elapsed = static_cast<int64_t>(clock->now_us() - start_us);
    const int64_t target = project.us_to_frame(project.frame_to_us(start) + elapsed);
    if (target >= end) return false;
    if (stream) {
      const int64_t rate = project.settings().sample_rate;
      const int64_t until = first_sample + (elapsed + static_cast<int64_t>(kPlayAheadUs)) * rate / 1000000;
      while (next_sample < until) {
        const int64_t chunk = until - next_sample < 1024 ? until - next_sample : 1024;
        if (!renderer.render_sound(project, next_sample, sound.view().first(static_cast<uint64_t>(chunk) * 2))) [[unlikely]] break;
        stream->write(samples_as_bytes(ArrayView<const int16_t>(sound.view().first(static_cast<uint64_t>(chunk) * 2))));
        next_sample += chunk;
      }
    }
    if (target != last) {
      graphics::Surface surface;
      surface.pixels = canvas.view();
      surface.width = surface.pitch = width;
      surface.height = height;
      if (renderer.render_frame(project, target, surface)) {
        kernel::ScopedMutex lock(mutex);
        for (uint64_t i = 0; i < shared.count(); ++i) shared[i] = canvas[i];
        shared_frame = target;
        fresh = true;
      }
      last = target;
    }
    return true;
  }
};

struct VideoEditor::ExportJob {
  ExportJob(allocators::IAllocator& allocator, const videoedit::MediaServices& services, UniquePointer<IFile> file)
      : sink(util::move(file)), exporter(allocator, services, sink), path(allocator) {}
  FileSink sink;
  videoedit::Exporter exporter;
  String path;
  int64_t total = 0;
  int64_t done_frames = 0;      // (atomic)
  ExportStatus status = ExportStatus::Ok;
  bool finished = false;        // (atomic) the thread has ended its work
  bool abandoned = false;       // (atomic) the window is going away: the thread reports nothing
  bool threaded = false;        // on a thread of its own (set before it starts), not run where start_export() is
};

UniquePointer<media::IByteSource> VideoEditor::Files::open(StringView path) {
  if (!fs_) return UniquePointer<media::IByteSource>();
  UniquePointer<IFile> file;
  if (fs_->open_file(path, OpenMode::Read, &file) != FileStatus::Ok || !file) return UniquePointer<media::IByteSource>();
  UniquePointer<FileByteSource> source = UniquePointer<FileByteSource>::make(allocator_, util::move(file));
  return UniquePointer<media::IByteSource>(static_cast<UniquePointer<FileByteSource>&&>(source));
}

bool VideoEditor::FileSink::write(uint64_t offset, ConstByteView data) {
  uint64_t written = 0;
  return file_->write(offset, data, &written) == FileStatus::Ok && written == data.size();
}

// --- Setting up -------------------------------------------------------------------------------------------------------------------------

bool VideoEditor::is_project_name(StringView path) { return has_extension(path, ".tcvideo") || videoedit::kdenlive::is_project_name(path); }

bool VideoEditor::is_media_name(StringView path) {
  for (const StringView& e : kMediaExtensions)
    if (has_extension(path, e)) return true;
  return false;
}

VideoEditor::VideoEditor(allocators::IAllocator& allocator)
    : DocumentFrame(allocator, "Video Editor", "Project", &g_projects),
      project_(allocator),
      last_report_(allocator),
      files_(allocator),
      menu_(allocator),
      tool_bar_(allocator),
      gap1_(allocator),
      gap2_(allocator),
      gap3_(allocator),
      add_media_(allocator, ToolGlyph::AddMedia),
      split_(allocator, ToolGlyph::SplitClip),
      start_(allocator, ToolGlyph::GoToStart),
      back_(allocator, ToolGlyph::PreviousFrame),
      play_(allocator, ToolGlyph::VideoPlay),
      on_(allocator, ToolGlyph::NextFrame),
      end_(allocator, ToolGlyph::GoToEnd),
      export_(allocator, ToolGlyph::Export),
      open_(allocator, ToolGlyph::Open),
      tools_{&open_, &add_media_, &split_, &start_, &back_, &play_, &on_, &end_, &export_},
      status_bar_(allocator),
      status_(allocator),
      time_(allocator),
      progress_(allocator),
      upper_(allocator),
      bin_panel_(allocator),
      bin_label_(allocator),
      bin_(allocator),
      bin_menu_(allocator),
      props_panel_(allocator),
      props_label_(allocator),
      props_column_(allocator),
      row_store_(allocator),
      opacity_(allocator),
      brightness_(allocator),
      contrast_(allocator),
      saturation_(allocator),
      scale_(allocator),
      offset_x_(allocator),
      offset_y_(allocator),
      volume_(allocator),
      fade_in_(allocator),
      fade_out_(allocator),
      speed_(allocator),
      transition_length_(allocator),
      position_(allocator),
      properties_{&position_, &speed_, &opacity_, &brightness_, &contrast_, &saturation_, &scale_, &offset_x_, &offset_y_, &volume_, &fade_in_, &fade_out_, &transition_length_},
      transition_(allocator),
      mute_(allocator),
      monitor_(allocator),
      timeline_(allocator, project_),
      clip_menu_(allocator),
      export_dialog_(allocator),
      title_dialog_(allocator),
      preview_pixels_(allocator) {
  set_bounds({32, 16, 960, 700});   // (fits a 1024 x 768 screen; the panels share what a larger window has: layout())
  set_padding(Insets::all(4));
  set_minimize_enabled(true);
  static_cast<void>(project_.reset());
  rebuild_services();

  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&call<&VideoEditor::update_menus>, this));
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New", {&call<&VideoEditor::new_now>, this}, "Ctrl+N");
    open_item_ = file->add_item("Open...", {&call<&VideoEditor::ask_open>, this}, "Ctrl+O");
    save_item_ = file->add_item("Save", {&call<&VideoEditor::save_now>, this}, "Ctrl+S");
    save_as_item_ = file->add_item("Save As...", {&call<&VideoEditor::ask_save_as>, this}, "Ctrl+Shift+S");
    file->add_separator();
    export_item_ = file->add_item("Export...", {&call<&VideoEditor::ask_export>, this}, "Ctrl+E");
    stop_export_item_ = file->add_item("Stop Export", {&call<&VideoEditor::stop_export_now>, this});
    file->add_separator();
    file->add_item("Exit", {&call<&VideoEditor::exit_now>, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    undo_item_ = edit->add_item("Undo", {&call<&VideoEditor::undo>, this}, "Ctrl+Z");
    redo_item_ = edit->add_item("Redo", {&call<&VideoEditor::redo>, this}, "Ctrl+Y");
    edit->add_separator();
    cut_item_ = edit->add_item("Cut", {&call<&VideoEditor::cut>, this}, "Ctrl+X");
    copy_item_ = edit->add_item("Copy", {&call<&VideoEditor::copy>, this}, "Ctrl+C");
    paste_item_ = edit->add_item("Paste", {&call<&VideoEditor::paste>, this}, "Ctrl+V");
    delete_item_ = edit->add_item("Delete", {&call<&VideoEditor::erase>, this}, "Del");
    ripple_item_ = edit->add_item("Delete and Close Gap", {&call<&VideoEditor::ripple_erase>, this}, "Shift+Del");
  }
  if (Menu* view = menu_.add_menu("View")) {
    zoom_in_item_ = view->add_item("Zoom In", {&call<&VideoEditor::zoom_in>, this}, "Ctrl+=");
    zoom_out_item_ = view->add_item("Zoom Out", {&call<&VideoEditor::zoom_out>, this}, "Ctrl+-");
    view->add_item("Fit Project to Window", {&call<&VideoEditor::zoom_fit>, this}, "Ctrl+0");
    view->add_separator();
    snap_item_ = view->add_item("Snap to Cuts", {&call<&VideoEditor::toggle_snap>, this});
    view->add_separator();
    tool_bar_item_ = view->add_item("Tool Bar", {&call<&VideoEditor::toggle_tool_bar>, this});
    status_bar_item_ = view->add_item("Status Bar", {&call<&VideoEditor::toggle_status_bar>, this});
    properties_item_ = view->add_item("Clip Properties Panel", {&call<&VideoEditor::toggle_properties>, this});
  }
  if (Menu* media = menu_.add_menu("Media")) {
    add_media_item_ = media->add_item("Add Media...", {&call<&VideoEditor::ask_media>, this}, "Ctrl+I");
    color_item_ = media->add_item("New Color Clip...", {&call<&VideoEditor::new_color>, this});
    media->add_item("New Title...", {&call<&VideoEditor::new_title>, this}, "Ctrl+T");
    edit_title_item_ = media->add_item("Edit Title...", {&call<&VideoEditor::edit_title>, this});
    media->add_separator();
    insert_item_ = media->add_item("Insert into Timeline", {&call<&VideoEditor::insert_selected_media>, this});
    rename_item_ = media->add_item("Rename", {&call<&VideoEditor::rename_media>, this}, "F2");
    remove_media_item_ = media->add_item("Remove from Project", {&call<&VideoEditor::remove_media>, this});
  }
  if (Menu* clip = menu_.add_menu("Clip")) {
    split_item_ = clip->add_item("Split Clip", {&call<&VideoEditor::split>, this}, "Ctrl+K");
    detach_item_ = clip->add_item("Detach Audio", {&call<&VideoEditor::detach_audio>, this});
    mute_item_ = clip->add_item("Mute Clip", {&call<&VideoEditor::toggle_clip_mute>, this});
    gap_item_ = clip->add_item("Close Gap", {&call<&VideoEditor::close_gap>, this});
    clip->add_separator();
    left_item_ = clip->add_item("Move Left a Frame", {&call<&VideoEditor::nudge_left>, this}, "Alt+Left");
    right_item_ = clip->add_item("Move Right a Frame", {&call<&VideoEditor::nudge_right>, this}, "Alt+Right");
    up_item_ = clip->add_item("Move to Track Above", {&call<&VideoEditor::clip_up>, this}, "Alt+Up");
    down_item_ = clip->add_item("Move to Track Below", {&call<&VideoEditor::clip_down>, this}, "Alt+Down");
    clip->add_separator();
    clip_props_item_ = clip->add_item("Properties", {&call<&VideoEditor::clip_properties>, this}, "Alt+Enter");
  }
  if (Menu* timeline = menu_.add_menu("Timeline")) {
    play_item_ = timeline->add_item("Play", {&call<&VideoEditor::play_now>, this}, "Space");
    timeline->add_item("Go to Start", {&call<&VideoEditor::go_start>, this}, "Home");
    timeline->add_item("Go to End", {&call<&VideoEditor::go_end>, this}, "End");
    timeline->add_item("Previous Frame", {&call<&VideoEditor::frame_back>, this}, "Left");
    timeline->add_item("Next Frame", {&call<&VideoEditor::frame_on>, this}, "Right");
    timeline->add_separator();
    timeline->add_item("Set In Point", {&call<&VideoEditor::set_in>, this}, "I");
    timeline->add_item("Set Out Point", {&call<&VideoEditor::set_out>, this}, "O");
    clear_zone_item_ = timeline->add_item("Clear Zone", {&call<&VideoEditor::clear_zone>, this});
    timeline->add_separator();
    timeline->add_item("Add Guide", {&call<&VideoEditor::add_guide>, this}, "G");
    remove_guide_item_ = timeline->add_item("Remove Guide", {&call<&VideoEditor::remove_guide>, this});
    timeline->add_item("Previous Guide", {&call<&VideoEditor::previous_guide>, this}, "Page Up");
    timeline->add_item("Next Guide", {&call<&VideoEditor::next_guide>, this}, "Page Down");
    timeline->add_separator();
    timeline->add_item("Add Video Track", {&call<&VideoEditor::add_video_track>, this});
    timeline->add_item("Add Audio Track", {&call<&VideoEditor::add_audio_track>, this});
    remove_track_item_ = timeline->add_item("Remove Track", {&call<&VideoEditor::remove_track>, this});
    track_mute_item_ = timeline->add_item("Mute Track", {&call<&VideoEditor::toggle_track_mute>, this});
    track_hide_item_ = timeline->add_item("Hide Track", {&call<&VideoEditor::toggle_track_hide>, this});
    track_lock_item_ = timeline->add_item("Lock Track", {&call<&VideoEditor::toggle_track_lock>, this});
  }
  if (Menu* settings = menu_.add_menu("Project")) {
    size_items_[0] = settings->add_item(kSizes[0].name, {&call<&VideoEditor::size_preset<0>>, this});
    size_items_[1] = settings->add_item(kSizes[1].name, {&call<&VideoEditor::size_preset<1>>, this});
    size_items_[2] = settings->add_item(kSizes[2].name, {&call<&VideoEditor::size_preset<2>>, this});
    size_items_[3] = settings->add_item(kSizes[3].name, {&call<&VideoEditor::size_preset<3>>, this});
    size_items_[4] = settings->add_item(kSizes[4].name, {&call<&VideoEditor::size_preset<4>>, this});
    settings->add_separator();
    rate_items_[0] = settings->add_item(kRates[0].name, {&call<&VideoEditor::rate_preset<0>>, this});
    rate_items_[1] = settings->add_item(kRates[1].name, {&call<&VideoEditor::rate_preset<1>>, this});
    rate_items_[2] = settings->add_item(kRates[2].name, {&call<&VideoEditor::rate_preset<2>>, this});
    rate_items_[3] = settings->add_item(kRates[3].name, {&call<&VideoEditor::rate_preset<3>>, this});
    rate_items_[4] = settings->add_item(kRates[4].name, {&call<&VideoEditor::rate_preset<4>>, this});
    rate_items_[5] = settings->add_item(kRates[5].name, {&call<&VideoEditor::rate_preset<5>>, this});
    rate_items_[6] = settings->add_item(kRates[6].name, {&call<&VideoEditor::rate_preset<6>>, this});
    rate_items_[7] = settings->add_item(kRates[7].name, {&call<&VideoEditor::rate_preset<7>>, this});
    for (MenuItem* item : size_items_)
      if (item) item->radio = true;
    for (MenuItem* item : rate_items_)
      if (item) item->radio = true;
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Video Editor", {&call<&VideoEditor::about>, this});
  static constexpr char kTitleKeys[] = {'f', 'e', 'v', 'm', 'c', 't', 'p', 'h'};
  for (uint32_t m = 0; m < menu_.menu_count() && m < sizeof(kTitleKeys); ++m) menu_.menu(m)->set_title_access_key(kTitleKeys[m]);

  // The tool bar: files and media, cutting, moving through time, export.
  tool_bar_.set_dock(DockStyle::Top);
  tool_bar_.set_size(0, 30);
  tool_bar_.set_padding(Insets::all(3));
  auto place = [&](Control& control, int32_t width) {
    control.set_dock(DockStyle::Left);
    control.set_size(width, 0);
    tool_bar_.add(&control);
  };
  static constexpr void (*kToolHandlers[kToolCount])(void*, Control&) = {&on_tool<0>, &on_tool<1>, &on_tool<2>, &on_tool<3>, &on_tool<4>,
                                                                        &on_tool<5>, &on_tool<6>, &on_tool<7>, &on_tool<8>};
  for (uint32_t i = 0; i < kToolCount; ++i) {
    tools_[i]->on_click({kToolHandlers[i], this});
    tools_[i]->on_hint_changed(Handler::immediate(&call<&VideoEditor::tool_hint>, this));
    place(*tools_[i], ToolButton::kSize);
    if (i == 1) place(gap1_, 8);
    if (i == 2) place(gap2_, 8);
    if (i == 7) place(gap3_, 8);
  }

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  time_.set_dock(DockStyle::Right);
  time_.set_size(200, 0);
  progress_.set_dock(DockStyle::Right);
  progress_.set_size(150, 0);
  progress_.set_visible(false);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&time_);
  status_bar_.add(&progress_);
  status_bar_.add(&status_);

  // The bin: what the project uses.
  bin_panel_.set_style(PanelStyle::Transparent);
  bin_panel_.set_dock(DockStyle::Left);
  bin_panel_.set_size(290, 0);
  bin_panel_.set_padding(Insets::all(2));
  bin_label_.set_text("Media:");
  bin_label_.set_dock(DockStyle::Top);
  bin_label_.set_size(0, 18);
  bin_.set_view_mode(ViewMode::Details);
  bin_.add_column("Name", 140);
  bin_.add_column("Kind", 60);
  bin_.add_column("Length", 70, Align::Right);
  bin_.set_dock(DockStyle::Fill);
  bin_.set_drag_source(&VideoEditor::bin_drag, this);
  bin_.on_item_activated(Handler::immediate(&call<&VideoEditor::bin_activated>, this));
  bin_.on_item_renamed(Handler::immediate(&call<&VideoEditor::bin_renamed>, this));
  bin_.on_selection_changed(Handler::immediate(&call<&VideoEditor::update_tools>, this));
  bin_insert_item_ = bin_menu_.add_item("Insert into Timeline", {&call<&VideoEditor::insert_selected_media>, this});
  bin_title_item_ = bin_menu_.add_item("Edit Title...", {&call<&VideoEditor::edit_title>, this});
  bin_rename_item_ = bin_menu_.add_item("Rename", {&call<&VideoEditor::rename_media>, this});
  bin_remove_item_ = bin_menu_.add_item("Remove from Project", {&call<&VideoEditor::remove_media>, this});
  bin_menu_.on_opening(Handler::immediate(&call<&VideoEditor::update_bin_menu>, this));
  bin_.set_context_menu(&bin_menu_);
  bin_panel_.add(&bin_label_);
  bin_panel_.add(&bin_);

  // The properties of the selected clip.
  props_panel_.set_style(PanelStyle::Transparent);
  props_panel_.set_dock(DockStyle::Right);
  props_panel_.set_size(290, 0);
  props_panel_.set_padding(Insets::all(2));
  props_label_.set_text("Clip properties:");
  props_label_.set_dock(DockStyle::Top);
  props_label_.set_size(0, 18);
  props_column_.set_dock(DockStyle::Fill);
  struct Spin {
    SpinBox& box;
    const char* label;
    int32_t low, high, step;
  };
  const Spin spins[kPropertyCount] = {{position_, "Start (frame):", 0, INT32_MAX, 1},   {speed_, "Speed (%):", 10, 1000, 10},
                                      {opacity_, "Opacity (%):", 0, 100, 5},             {brightness_, "Brightness:", -100, 100, 5},
                                      {contrast_, "Contrast:", -100, 100, 5},            {saturation_, "Saturation (%):", 0, 200, 5},
                                      {scale_, "Size (%):", 10, 400, 5},                 {offset_x_, "Across (%):", -100, 100, 1},
                                      {offset_y_, "Down (%):", -100, 100, 1},             {volume_, "Volume (%):", 0, 400, 5},
                                      {fade_in_, "Fade in (frames):", 0, INT32_MAX, 1}, {fade_out_, "Fade out (frames):", 0, INT32_MAX, 1},
                                      {transition_length_, "Transition frames:", 0, INT32_MAX, 1}};
  uint32_t row = 0;
  const auto add_row = [&](const char* label, Control& field) {
    UniquePointer<DialogRow> made = UniquePointer<DialogRow>::make(allocator, allocator);
    if (!made) [[unlikely]] return;
    made->build(label, field, nullptr, 24, 150);
    props_column_.add(&made->panel);
    rows_[row++] = made.get();
    static_cast<void>(row_store_.push_back(util::move(made)));
  };
  for (uint32_t i = 0; i < kPropertyCount; ++i) {
    spins[i].box.set_range(spins[i].low, spins[i].high);
    spins[i].box.set_step(spins[i].step);
    spins[i].box.on_value_changed(Handler::immediate(&call<&VideoEditor::property_changed>, this));
    add_row(spins[i].label, spins[i].box);
    if (i == kPropertyCount - 2) {   // (the transition's kind comes before its length)
      transition_.add_item("None");
      for (uint32_t k = 0; k + 1 < kTransitionChoices; ++k) transition_.add_item(videoedit::transition_name(static_cast<TransitionKind>(k)));
      transition_.on_selection_changed(Handler::immediate(&call<&VideoEditor::transition_picked>, this));
      add_row("Transition:", transition_);
    }
  }
  mute_.set_text("Mute the clip's sound");
  mute_.on_changed(Handler::immediate(&call<&VideoEditor::mute_toggled>, this));
  add_row("Sound:", mute_);
  props_panel_.add(&props_label_);
  props_panel_.add(&props_column_);

  // The monitor between them, the timeline under all three.
  monitor_.set_dock(DockStyle::Fill);
  monitor_.on_tick(Handler::immediate(&call<&VideoEditor::pull_playback_now>, this));
  upper_.set_style(PanelStyle::Transparent);
  upper_.set_dock(DockStyle::Fill);
  upper_.add(&bin_panel_);
  upper_.add(&props_panel_);
  upper_.add(&monitor_);
  timeline_.set_dock(DockStyle::Bottom);
  timeline_.set_size(0, kTimelineHeight);
  timeline_.on_changed(Handler::immediate(&call<&VideoEditor::timeline_edited>, this));
  timeline_.on_failed(Handler::immediate(&call<&VideoEditor::failed>, this));
  timeline_.on_playhead_changed(Handler::immediate(&call<&VideoEditor::timeline_moved>, this));
  timeline_.on_selection_changed(Handler::immediate(&call<&VideoEditor::timeline_selected>, this));
  timeline_.on_activated(Handler::immediate(&call<&VideoEditor::timeline_activated>, this));
  clip_split_item_ = clip_menu_.add_item("Split Clip", {&call<&VideoEditor::split>, this});
  clip_detach_item_ = clip_menu_.add_item("Detach Audio", {&call<&VideoEditor::detach_audio>, this});
  clip_mute_item_ = clip_menu_.add_item("Mute Clip", {&call<&VideoEditor::toggle_clip_mute>, this});
  clip_delete_item_ = clip_menu_.add_item("Delete", {&call<&VideoEditor::erase>, this});
  clip_menu_.add_separator();
  clip_properties_item_ = clip_menu_.add_item("Properties", {&call<&VideoEditor::clip_properties>, this});
  clip_menu_.on_opening(Handler::immediate(&call<&VideoEditor::update_clip_menu>, this));
  timeline_.set_context_menu(&clip_menu_);

  add(&menu_);
  add(&tool_bar_);
  add(&status_bar_);
  add(&timeline_);
  add(&upper_);   // Fill goes last
  monitor_.set_aspect(project_.settings().width, project_.settings().height);
  project_changed();
  say("Add videos, sounds and pictures with Media > Add Media, then drag them onto the timeline.");
  welcome_ = true;
}

VideoEditor::~VideoEditor() {
  stop_player();
  if (export_job_) {
    __atomic_store_n(&export_job_->abandoned, true, __ATOMIC_RELEASE);
    __atomic_store_n(&export_stop_, true, __ATOMIC_RELEASE);
    if (export_thread_) kernel::join(export_thread_);
    export_thread_ = nullptr;
  }
}

void VideoEditor::rebuild_services() {
  services_.files = &files_;
  renderer_ = UniquePointer<videoedit::Renderer>::make(allocator(), allocator(), services_);
  preview_frame_ = -1;
}

void VideoEditor::set_file_system(filesystem::IFileSystem* fs) {
  UiGuard lock(this);
  stop_player();
  fs_ = fs;
  files_.set_file_system(fs);
  rebuild_services();
  render_preview();
}

void VideoEditor::set_media_services(audio::AudioMixer* mixer, hardware::SystemVideoCodecs* codecs, const hardware::IClock* clock) {
  UiGuard lock(this);
  stop_player();
  mixer_ = mixer;
  services_.codecs = codecs;
  services_.clock = clock;
  rebuild_services();
  render_preview();
}

ToolButton& VideoEditor::tool(ToolGlyph icon) {
  for (ToolButton* button : tools_)
    if (button->icon() == icon) return *button;
  return *tools_[0];
}

VideoEditor::Target VideoEditor::target() const { return timeline_.focused() ? Target::Timeline : bin_.focused() ? Target::Bin : Target::Other; }

void VideoEditor::focus_timeline() {
  if (Window* w = window()) w->set_focus(&timeline_);
}

void VideoEditor::layout() {
  // The bin and the properties take a quarter of the width each, within what their columns and labels need; the monitor has the rest.
  const int32_t width = static_cast<int32_t>(bounds().width);
  const int32_t bin = width / 4 < 200 ? 200 : width / 4 > 320 ? 320 : width / 4;
  const int32_t props = width / 4 < 250 ? 250 : width / 4 > 320 ? 320 : width / 4;
  if (static_cast<int32_t>(bin_panel_.bounds().width) != bin) bin_panel_.set_size(bin, 0);
  if (static_cast<int32_t>(props_panel_.bounds().width) != props) props_panel_.set_size(props, 0);
  DocumentFrame::layout();
  const Rect2D r = monitor_.picture_rect();
  if (r.width != preview_.width || r.height != preview_.height) render_preview();
}

// --- What the menus, the tool bar and the status bar show -------------------------------------------------------------------------------

const Clip* VideoEditor::selected_clip() const { return timeline_.selected_clip() ? project_.clip(timeline_.selected_clip()) : nullptr; }

// The bin item that is selected (0: none). The bin lists the items in the project's order.
uint32_t VideoEditor::selected_media() const {
  const int32_t item = bin_.selected_item();
  return item >= 0 && static_cast<uint32_t>(item) < project_.media_count() ? project_.media_at(static_cast<uint32_t>(item)).id : 0;
}

void VideoEditor::update_menus() {
  UiGuard lock(this);
  const Target where = target();
  const Clip* clip = selected_clip();
  const uint32_t media = selected_media();
  const MediaItem* item = media ? project_.find_media(media) : nullptr;
  const uint32_t track = timeline_.current_track();
  const bool has_track = track < project_.track_count();
  const bool busy = exporting();
  if (open_item_) open_item_->set_enabled(can_open());
  if (save_item_) save_item_->set_enabled(can_save());
  if (save_as_item_) save_as_item_->set_enabled(can_open());
  if (export_item_) export_item_->set_enabled(fs_ && project_.duration() > 0 && !busy);
  if (stop_export_item_) stop_export_item_->set_enabled(busy);
  if (undo_item_) undo_item_->set_enabled(project_.can_undo());
  if (redo_item_) redo_item_->set_enabled(project_.can_redo());
  if (cut_item_) cut_item_->set_enabled(clip != nullptr);
  if (copy_item_) copy_item_->set_enabled(clip != nullptr);
  if (paste_item_) paste_item_->set_enabled(copied_.valid && has_track);
  if (delete_item_) delete_item_->set_enabled(where == Target::Bin ? media != 0 : clip != nullptr);
  if (ripple_item_) ripple_item_->set_enabled(clip != nullptr);
  if (zoom_in_item_) zoom_in_item_->set_enabled(timeline_.can_zoom_in());
  if (zoom_out_item_) zoom_out_item_->set_enabled(timeline_.can_zoom_out());
  if (snap_item_) snap_item_->set_checked(timeline_.snapping());
  if (tool_bar_item_) tool_bar_item_->set_checked(tool_bar_shown_);
  if (status_bar_item_) status_bar_item_->set_checked(status_bar_shown_);
  if (properties_item_) properties_item_->set_checked(properties_shown_);
  if (add_media_item_) add_media_item_->set_enabled(can_open());
  if (color_item_) color_item_->set_enabled(color_dialog_ != nullptr);
  if (edit_title_item_) edit_title_item_->set_enabled(item && item->kind == MediaKind::Title);
  if (insert_item_) insert_item_->set_enabled(item != nullptr);
  if (rename_item_) rename_item_->set_enabled(item != nullptr);
  if (remove_media_item_) remove_media_item_->set_enabled(item != nullptr);
  const bool splittable = clip && timeline_.playhead() > clip->position && timeline_.playhead() < clip->end();
  if (split_item_) split_item_->set_enabled(splittable);
  const MediaItem* clip_media = clip ? project_.find_media(clip->media) : nullptr;
  uint32_t clip_track = 0, clip_index = 0;
  const bool on_video = clip && project_.find_clip(clip->id, &clip_track, &clip_index) && project_.track(clip_track).kind == TrackKind::Video;
  if (detach_item_) detach_item_->set_enabled(on_video && clip_media && clip_media->has_audio && !clip->muted);
  if (mute_item_) {
    mute_item_->set_enabled(clip_media && clip_media->has_audio);
    mute_item_->set_checked(clip && clip->muted);
  }
  if (gap_item_) gap_item_->set_enabled(has_track && !project_.clip_at(track, timeline_.playhead()) && timeline_.next_cut(timeline_.playhead()) != timeline_.playhead());
  MenuItem* const clip_items[] = {left_item_, right_item_, up_item_, down_item_, clip_props_item_};
  for (MenuItem* m : clip_items)
    if (m) m->set_enabled(clip != nullptr);
  if (play_item_) {
    play_item_->set_enabled(services_.clock != nullptr && project_.duration() > 0);
    play_item_->set_checked(playing_);
  }
  if (clear_zone_item_) clear_zone_item_->set_enabled(timeline_.zone_in() >= 0);
  bool on_guide = false;
  for (uint32_t i = 0; i < project_.guide_count(); ++i) on_guide |= project_.guide(i).frame == timeline_.playhead();
  if (remove_guide_item_) remove_guide_item_->set_enabled(on_guide);
  if (remove_track_item_) remove_track_item_->set_enabled(has_track && project_.track_count() > 1);
  if (track_mute_item_) track_mute_item_->set_checked(has_track && project_.track(track).muted);
  if (track_hide_item_) {
    track_hide_item_->set_enabled(has_track && project_.track(track).kind == TrackKind::Video);
    track_hide_item_->set_checked(has_track && project_.track(track).hidden);
  }
  if (track_lock_item_) track_lock_item_->set_checked(has_track && project_.track(track).locked);
  const ProjectSettings& s = project_.settings();
  for (uint32_t i = 0; i < kSizeCount; ++i)
    if (size_items_[i]) size_items_[i]->set_checked(s.width == kSizes[i].width && s.height == kSizes[i].height);
  for (uint32_t i = 0; i < kRateCount; ++i)
    if (rate_items_[i]) rate_items_[i]->set_checked(s.fps_num * kRates[i].den == kRates[i].num * s.fps_den);
}

void VideoEditor::update_bin_menu() {
  UiGuard lock(this);
  const uint32_t media = selected_media();
  const MediaItem* item = media ? project_.find_media(media) : nullptr;
  if (bin_insert_item_) bin_insert_item_->set_enabled(item != nullptr);
  if (bin_title_item_) bin_title_item_->set_enabled(item && item->kind == MediaKind::Title);
  if (bin_rename_item_) bin_rename_item_->set_enabled(item != nullptr);
  if (bin_remove_item_) bin_remove_item_->set_enabled(item != nullptr);
}

void VideoEditor::update_clip_menu() {
  UiGuard lock(this);
  update_menus();   // (the same conditions)
  const Clip* clip = selected_clip();
  if (clip_split_item_) clip_split_item_->set_enabled(split_item_ && split_item_->enabled());
  if (clip_detach_item_) clip_detach_item_->set_enabled(detach_item_ && detach_item_->enabled());
  if (clip_mute_item_) {
    clip_mute_item_->set_enabled(mute_item_ && mute_item_->enabled());
    clip_mute_item_->set_checked(clip && clip->muted);
  }
  if (clip_delete_item_) clip_delete_item_->set_enabled(clip != nullptr);
  if (clip_properties_item_) clip_properties_item_->set_enabled(clip != nullptr);
}

void VideoEditor::update_tools() {
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  open_.set_enabled(can_open());
  add_media_.set_enabled(can_open());
  split_.set_enabled(clip && timeline_.playhead() > clip->position && timeline_.playhead() < clip->end());
  const bool can_play = services_.clock != nullptr && project_.duration() > 0;
  play_.set_enabled(can_play || playing_);
  play_.set_checked(playing_);
  start_.set_enabled(timeline_.playhead() > 0);
  back_.set_enabled(timeline_.playhead() > 0);
  export_.set_enabled(fs_ && project_.duration() > 0 && !exporting());
}

void VideoEditor::update_time() {
  String text(allocator()), now(allocator()), all(allocator());
  if (TimelineView::format_timecode(project_, timeline_.playhead(), &now) && TimelineView::format_timecode(project_, project_.duration(), &all) &&
      format_message(&text, "%1 / %2", now.view(), all.view()) && !text.view().equals(time_.text()))
    time_.set_text(text.view());
  monitor_.set_caption(now.view());
}

void VideoEditor::tool_hint() {
  UiGuard lock(this);
  for (ToolButton* button : tools_) {
    if (!button->wants_hint()) continue;
    // The button's name, with the shortcut of its menu item.
    String text(allocator());
    StringView shortcut;
    for (uint32_t m = 0; m < menu_.menu_count() && shortcut.empty(); ++m) {
      Menu* menu = menu_.menu(m);
      for (uint32_t i = 0; i < menu->item_count(); ++i) {
        const MenuItem* item = menu->item(i);
        StringView name = item->text.view();
        if (name.size() > 3 && name.substr(name.size() - 3).equals("...")) name = name.first(name.size() - 3);
        if (name.equals(button->name()) && !item->shortcut.empty()) shortcut = item->shortcut.view();
      }
    }
    if (!shortcut.empty()) format_message(&text, "%1 (%2)", button->name(), shortcut);
    else static_cast<void>(text.assign(button->name()));
    hinting_ = true;
    say(text.view());
    return;
  }
  if (hinting_) {
    hinting_ = false;
    say(StringView());
  }
}

// --- The project changed ----------------------------------------------------------------------------------------------------------------

void VideoEditor::project_changed() {
  UiGuard lock(this);
  timeline_.project_changed();
  monitor_.set_aspect(project_.settings().width, project_.settings().height);
  refresh_bin();
  sync_properties();
  render_preview();
  update_time();
  update_tools();
  if (playing_) {   // (the player has a copy of the project as it was: it starts again from here with the new one)
    stop_player();
    play();
  }
}

void VideoEditor::refresh_bin() {
  const int32_t was = bin_.selected_item();
  bin_.clear_items();
  String length(allocator());
  for (uint32_t i = 0; i < project_.media_count(); ++i) {
    const MediaItem& m = project_.media_at(i);
    length.clear();
    const int64_t frames = project_.media_frames(m);
    if (frames > 0) static_cast<void>(TimelineView::format_timecode(project_, frames, &length));
    const StringView cells[] = {m.name.view(), videoedit::media_kind_name(m.kind), length.view()};
    static_cast<void>(bin_.add_item(cells, 3, ItemIcon::File));
  }
  const int32_t count = static_cast<int32_t>(project_.media_count());
  if (count > 0) bin_.select_item(was < 0 ? -1 : was < count ? was : count - 1);
}

// The properties panel shows the selected clip (and is disabled when there is none).
void VideoEditor::sync_properties() {
  const Clip* clip = selected_clip();
  const bool was = syncing_;
  syncing_ = true;
  const Effects fx = clip ? clip->fx : Effects();
  const int64_t values[kPropertyCount] = {clip ? clip->position : 0, clip ? clip->speed : 100, fx.opacity, fx.brightness, fx.contrast, fx.saturation, fx.scale,
                                          fx.offset_x, fx.offset_y, fx.volume, fx.fade_in, fx.fade_out, clip ? clip->transition_frames : 0};
  for (uint32_t i = 0; i < kPropertyCount; ++i) {
    properties_[i]->set_enabled(clip != nullptr);
    properties_[i]->set_value(static_cast<int32_t>(values[i] > INT32_MAX ? INT32_MAX : values[i]));
  }
  transition_.set_enabled(clip != nullptr);
  transition_.set_selected_index(clip && clip->transition_frames > 0 ? static_cast<int32_t>(clip->transition) + 1 : 0);
  transition_length_.set_enabled(clip && clip->transition_frames > 0);
  const MediaItem* item = clip ? project_.find_media(clip->media) : nullptr;
  mute_.set_enabled(item && item->has_audio);
  mute_.set_checked(clip && clip->muted);
  // A picture-less clip has nothing to colour or place; a silent one no volume.
  const bool picture = item && (item->has_video || item->kind != MediaKind::Audio);
  SpinBox* const picture_boxes[] = {&opacity_, &brightness_, &contrast_, &saturation_, &scale_, &offset_x_, &offset_y_};
  for (SpinBox* box : picture_boxes)
    if (clip) box->set_enabled(picture);
  if (clip) volume_.set_enabled(item && item->has_audio);
  if (clip) speed_.set_enabled(item && (item->kind == MediaKind::Video || item->kind == MediaKind::Audio));
  props_label_.set_text(clip ? (item ? item->name.view() : StringView("(missing media)")) : StringView("No clip selected"));
  syncing_ = was;
}

void VideoEditor::report(Status status, const char* done) {
  if (status != Status::Ok) {
    say(refusal(status));
    sync_properties();
    return;
  }
  if (welcome_) welcome_ = false;
  project_changed();
  say(done ? StringView(done) : StringView());
}

void VideoEditor::property_changed() {
  if (syncing_) return;
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  if (!clip) return;
  const uint32_t id = clip->id;
  Effects fx = clip->fx;
  fx.opacity = static_cast<uint8_t>(opacity_.value());
  fx.brightness = static_cast<int16_t>(brightness_.value());
  fx.contrast = static_cast<int16_t>(contrast_.value());
  fx.saturation = static_cast<uint16_t>(saturation_.value());
  fx.scale = static_cast<uint16_t>(scale_.value());
  fx.offset_x = static_cast<int16_t>(offset_x_.value());
  fx.offset_y = static_cast<int16_t>(offset_y_.value());
  fx.volume = static_cast<uint16_t>(volume_.value());
  fx.fade_in = fade_in_.value();
  fx.fade_out = fade_out_.value();
  Status status = Status::Ok;
  if (!(fx == clip->fx)) status = project_.set_effects(id, fx);
  clip = project_.clip(id);
  if (status == Status::Ok && clip && speed_.value() != clip->speed) status = project_.set_speed(id, static_cast<uint16_t>(speed_.value()));
  clip = project_.clip(id);
  if (status == Status::Ok && clip && position_.value() != clip->position) {
    uint32_t track = 0, index = 0;
    if (project_.find_clip(id, &track, &index)) status = project_.move_clip(id, track, position_.value());
  }
  clip = project_.clip(id);
  if (status == Status::Ok && clip && clip->transition_frames > 0 && transition_length_.value() != clip->transition_frames)
    status = project_.set_transition(id, clip->transition, transition_length_.value() > 0 ? transition_length_.value() : 1);
  report(status, nullptr);
}

void VideoEditor::transition_picked() {
  if (syncing_) return;
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  if (!clip) return;
  const int32_t choice = transition_.selected_index();
  // A new transition takes a second (or the clip, if that is shorter).
  const auto& s = project_.settings();
  int64_t frames = clip->transition_frames > 0 ? clip->transition_frames : (s.fps_num + s.fps_den - 1) / s.fps_den;
  frames = frames > clip->length ? clip->length : frames;
  const Status status = choice <= 0 ? project_.set_transition(clip->id, clip->transition, 0)
                                    : project_.set_transition(clip->id, static_cast<TransitionKind>(choice - 1), frames);
  report(status, nullptr);
}

void VideoEditor::mute_toggled() {
  if (syncing_) return;
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  if (clip) report(project_.set_muted(clip->id, mute_.checked()), nullptr);
}

// --- The monitor ------------------------------------------------------------------------------------------------------------------------

bool VideoEditor::ensure_preview_size() {
  const Rect2D r = monitor_.picture_rect();
  if (r.width < 2 || r.height < 2) {
    preview_ = graphics::Surface();
    return false;
  }
  if (preview_.width == r.width && preview_.height == r.height && preview_pixels_.count() == uint64_t{r.width} * r.height) return true;
  if (!preview_pixels_.resize(uint64_t{r.width} * r.height)) [[unlikely]] {
    preview_ = graphics::Surface();
    return false;
  }
  preview_.pixels = preview_pixels_.view();
  preview_.width = preview_.pitch = r.width;
  preview_.height = r.height;
  preview_frame_ = -1;
  return true;
}

void VideoEditor::render_preview() {
  if (playing_ || !renderer_) return;
  if (!ensure_preview_size()) {
    monitor_.set_picture(nullptr);
    return;
  }
  const int64_t frame = timeline_.playhead();
  if (frame == preview_frame_ && project_.revision() == preview_revision_) return;
  if (!renderer_->render_frame(project_, frame, preview_)) [[unlikely]] {
    say("There is not enough memory to show this frame.");
    monitor_.set_picture(nullptr);
    return;
  }
  preview_frame_ = frame;
  preview_revision_ = project_.revision();
  monitor_.set_picture(&preview_);
  if (renderer_->missing() != 0 && !hinting_) say("Some media of this frame could not be read: they are left out. Their files may have been moved or deleted.");
}

void VideoEditor::go_to(int64_t frame) {
  UiGuard lock(this);
  if (playing_) pause();
  timeline_.set_playhead(frame < 0 ? 0 : frame);
  timeline_moved();
}

void VideoEditor::timeline_moved() {
  UiGuard lock(this);
  if (playing_) return;   // (the player moves the playhead itself)
  render_preview();
  update_time();
  update_tools();
}

void VideoEditor::timeline_selected() {
  UiGuard lock(this);
  sync_properties();
  update_tools();
}

void VideoEditor::timeline_edited() {
  UiGuard lock(this);
  if (welcome_) {
    welcome_ = false;
    say(StringView());
  }
  project_changed();
}

void VideoEditor::failed() {
  UiGuard lock(this);
  say(refusal(timeline_.last_status()));
}

void VideoEditor::timeline_activated() { clip_properties(); }

void VideoEditor::clip_properties() {
  UiGuard lock(this);
  if (!selected_clip()) return;
  if (!properties_shown_) toggle_properties();
  if (Window* w = window()) w->set_focus(&position_);
}

// --- Edit -------------------------------------------------------------------------------------------------------------------------------

void VideoEditor::undo() {
  UiGuard lock(this);
  if (!project_.can_undo()) return;
  const Status status = project_.undo();
  report(status, status == Status::Ok ? "Undone." : nullptr);
}

void VideoEditor::redo() {
  UiGuard lock(this);
  if (!project_.can_redo()) return;
  const Status status = project_.redo();
  report(status, status == Status::Ok ? "Redone." : nullptr);
}

void VideoEditor::copy() {
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  if (!clip) return;
  copied_.valid = true;
  copied_.media = clip->media;
  copied_.in = clip->in;
  copied_.length = clip->length;
  copied_.speed = clip->speed;
  copied_.muted = clip->muted;
  copied_.fx = clip->fx;
  copied_.transition = clip->transition;
  copied_.transition_frames = clip->transition_frames;
  say("Copied the clip. Paste puts it at the playhead.");
}

void VideoEditor::cut() {
  UiGuard lock(this);
  if (!selected_clip()) return;
  copy();
  if (timeline_.remove_selected(false)) say("Cut the clip. Paste puts it at the playhead; Undo brings it back.");
}

// The copied clip goes to the playhead, on the current track (or the first one of the right kind where it fits).
void VideoEditor::paste() {
  UiGuard lock(this);
  if (!copied_.valid || !project_.find_media(copied_.media)) {
    if (copied_.valid) say("The media of the copied clip is no longer in the project.");
    return;
  }
  const int64_t at = timeline_.playhead();
  uint32_t track = timeline_.current_track();
  uint32_t id = 0;
  project_.begin_group();
  Status status = project_.add_clip(track, copied_.media, at, copied_.in, copied_.length, &id);
  for (uint32_t t = 0; (status == Status::Overlap || status == Status::WrongTrack || status == Status::Locked) && t < project_.track_count(); ++t) {
    if (t == timeline_.current_track()) continue;
    status = project_.add_clip(t, copied_.media, at, copied_.in, copied_.length, &id);
    track = t;
  }
  if (status == Status::Ok && copied_.speed != 100) status = project_.set_speed(id, copied_.speed);
  if (status == Status::Ok) status = project_.set_effects(id, copied_.fx);
  if (status == Status::Ok && copied_.muted) status = project_.set_muted(id, true);
  if (status == Status::Ok && copied_.transition_frames > 0) status = project_.set_transition(id, copied_.transition, copied_.transition_frames);
  project_.end_group();
  if (status != Status::Ok && id != 0) {   // (a piece of the paste failed: the clip goes again, as one undo step)
    static_cast<void>(project_.undo());
  }
  if (status == Status::Ok) timeline_.select_clip(id);
  report(status, status == Status::Ok ? "Pasted the clip at the playhead." : nullptr);
}

void VideoEditor::erase() {
  UiGuard lock(this);
  if (target() == Target::Bin) {
    remove_media();
    return;
  }
  if (timeline_.remove_selected(false)) say("Deleted the clip. Undo brings it back.");
}

void VideoEditor::ripple_erase() {
  UiGuard lock(this);
  if (timeline_.remove_selected(true)) say("Deleted the clip and closed the gap. Undo brings it back.");
}

// --- View -------------------------------------------------------------------------------------------------------------------------------

void VideoEditor::zoom_in() { timeline_.zoom_in(); }
void VideoEditor::zoom_out() { timeline_.zoom_out(); }
void VideoEditor::zoom_fit() { timeline_.zoom_to_fit(); }
void VideoEditor::toggle_snap() { timeline_.set_snapping(!timeline_.snapping()); }

void VideoEditor::toggle_tool_bar() {
  UiGuard lock(this);
  tool_bar_shown_ = !tool_bar_shown_;
  tool_bar_.set_visible(tool_bar_shown_);
  layout();
}

void VideoEditor::toggle_status_bar() {
  UiGuard lock(this);
  status_bar_shown_ = !status_bar_shown_;
  status_bar_.set_visible(status_bar_shown_);
  layout();
}

void VideoEditor::toggle_properties() {
  UiGuard lock(this);
  properties_shown_ = !properties_shown_;
  if (!properties_shown_ && window() && window()->focus() && inside(&props_panel_, window()->focus())) focus_timeline();
  props_panel_.set_visible(properties_shown_);
  layout();
}

// --- Media ------------------------------------------------------------------------------------------------------------------------------

void VideoEditor::ask_media() {
  if (!can_open() || !manager()) return;   // (the menu item is disabled then)
  String start(allocator());
  if (!start.assign(filesystem::layout::kVideo) || !start.push_back('/')) [[unlikely]] start.clear();
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Add Media", kMediaFilters, 5, start.view(), {&VideoEditor::on_media_picked, this}))
    say("The Open dialog is already open for another window.");
}

void VideoEditor::on_media_picked(void* self, Control&) {
  auto* e = static_cast<VideoEditor*>(self);
  if (e->dialog_->accepted()) static_cast<void>(e->add_media_file(e->dialog_->selected_path()));
}

uint32_t VideoEditor::add_media_file(StringView requested) {
  UiGuard lock(this);
  String path(allocator());
  if (!fs_ || !normalize(requested, &path) || path.empty()) return 0;
  const StringView name = name_of(path.view());
  // (an item of that file is there already: it is the one)
  for (uint32_t i = 0; i < project_.media_count(); ++i)
    if (project_.media_at(i).path.view().equals(path.view())) {
      bin_.select_item(static_cast<int32_t>(i));
      say("That file is in the project already: it is selected in the bin.");
      return project_.media_at(i).id;
    }
  MediaItem item(allocator());
  const videoedit::ProbeResult probed = videoedit::probe_media(services_, path.view(), allocator(), &item);
  if (probed != videoedit::ProbeResult::Ok) {
    switch (probed) {
      case videoedit::ProbeResult::NotFound: notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(FileStatus::NotFound, false)); break;
      case videoedit::ProbeResult::NoVideoDecoder:
        notify(NoticeKind::Error, "\"%1\" is a video this computer has no decoder for. Convert it to H.264 or VP9 with another program first.", name);
        break;
      case videoedit::ProbeResult::TooLarge: notify(NoticeKind::Error, "\"%1\" is a picture too large for the editor, which takes pictures of up to 256 MB.", name); break;
      case videoedit::ProbeResult::OutOfMemory: notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(FileStatus::OutOfMemory, false)); break;
      default: notify(NoticeKind::Error, "\"%1\" is not a video, sound or picture the editor can read.", name); break;
    }
    return 0;
  }
  uint32_t id = 0;
  const Status status = project_.add_media(util::move(item), &id);
  if (status != Status::Ok) {
    report(status, nullptr);
    return 0;
  }
  project_changed();
  bin_.select_item(static_cast<int32_t>(project_.media_count()) - 1);
  String message(allocator());
  format_message(&message, "Added \"%1\". Drag it onto a track, or press Enter in the bin to put it at the playhead.", name);
  welcome_ = false;
  say(message.view());
  update_tools();
  return id;
}

bool VideoEditor::insert_media(uint32_t media) {
  UiGuard lock(this);
  if (!project_.find_media(media)) return false;
  const int64_t at = timeline_.playhead();
  uint32_t id = 0, track = timeline_.current_track();
  Status status = project_.add_clip(track, media, at, 0, 0, &id);
  for (uint32_t t = 0; status != Status::Ok && status != Status::OutOfMemory && status != Status::NotFound && t < project_.track_count(); ++t) {
    if (t == timeline_.current_track()) continue;
    track = t;
    status = project_.add_clip(t, media, at, 0, 0, &id);
  }
  if (status == Status::Ok) timeline_.select_clip(id);
  report(status, status == Status::Ok ? "Put the clip on the timeline at the playhead." : nullptr);
  return status == Status::Ok;
}

void VideoEditor::insert_selected_media() {
  const uint32_t media = selected_media();
  if (media) static_cast<void>(insert_media(media));
}

void VideoEditor::bin_activated() { insert_selected_media(); }

bool VideoEditor::bin_drag(void* self, int32_t item, String* text) {
  auto* e = static_cast<VideoEditor*>(self);
  if (item < 0 || static_cast<uint32_t>(item) >= e->project_.media_count()) return false;
  return TimelineView::media_drag_text(e->project_.media_at(static_cast<uint32_t>(item)).id, text);
}

void VideoEditor::rename_media() {
  UiGuard lock(this);
  if (!selected_media()) return;
  if (Window* w = window()) w->set_focus(&bin_);
  static_cast<void>(bin_.begin_rename());
}

void VideoEditor::bin_renamed() {
  UiGuard lock(this);
  const int32_t item = bin_.renamed_item();
  if (item < 0 || static_cast<uint32_t>(item) >= project_.media_count()) return;
  const StringView name = bin_.renamed_text().trimmed();
  if (name.empty()) {
    say("A media item needs a name.");
    refresh_bin();
    return;
  }
  report(project_.rename_media(project_.media_at(static_cast<uint32_t>(item)).id, name), "Renamed. Undo gives it its old name back.");
}

void VideoEditor::remove_media() {
  UiGuard lock(this);
  const uint32_t media = selected_media();
  if (!media) return;
  const uint32_t uses = project_.uses_of(media);
  const Status status = project_.remove_media(media);
  if (status == Status::Ok) renderer_->forget(media);
  report(status, uses ? "Removed it from the project, with its clips. Undo brings them back." : "Removed it from the project. Undo brings it back.");
}

void VideoEditor::new_color() {
  if (!color_dialog_ || !manager()) return;
  if (!color_dialog_->show(*manager(), "New Color Clip", 0xFF000000u, {&VideoEditor::on_color_picked, this})) say("The Color dialog is already open for another window.");
}

void VideoEditor::on_color_picked(void* self, Control&) {
  auto* e = static_cast<VideoEditor*>(self);
  UiGuard lock(e);
  if (!e->color_dialog_->accepted()) return;
  MediaItem item(e->allocator());
  item.kind = MediaKind::Color;
  item.has_video = true;
  item.color = e->color_dialog_->color() | 0xFF000000u;
  // "Color #RRGGBB"
  static constexpr char kHex[] = "0123456789ABCDEF";
  char hex[7];
  for (uint32_t i = 0; i < 6; ++i) hex[i] = kHex[(item.color >> (20 - 4 * i)) & 0xF];
  if (!item.name.assign("Color #") || !item.name.append(StringView(hex, 6))) [[unlikely]] return;
  uint32_t id = 0;
  const Status status = e->project_.add_media(util::move(item), &id);
  if (status == Status::Ok) {
    e->project_changed();
    e->bin_.select_item(static_cast<int32_t>(e->project_.media_count()) - 1);
  }
  e->report(status, "Added a color clip to the bin.");
}

void VideoEditor::new_title() {
  if (!manager()) return;
  editing_title_ = 0;
  if (!title_dialog_.show(*manager(), "New Title", StringView(), videoedit::TitleStyle(), {&VideoEditor::on_title_done, this}))
    say("The Title dialog is already open.");
}

void VideoEditor::edit_title() {
  const uint32_t media = selected_media();
  const MediaItem* item = media ? project_.find_media(media) : nullptr;
  if (!item || item->kind != MediaKind::Title || !manager()) return;
  editing_title_ = media;
  if (!title_dialog_.show(*manager(), "Edit Title", item->text.view(), item->title, {&VideoEditor::on_title_done, this})) say("The Title dialog is already open.");
}

void VideoEditor::on_title_done(void* self, Control&) {
  auto* e = static_cast<VideoEditor*>(self);
  UiGuard lock(e);
  if (!e->title_dialog_.accepted()) return;
  const StringView text = e->title_dialog_.text();
  const videoedit::TitleStyle style = e->title_dialog_.style();
  if (e->editing_title_) {
    const Status status = e->project_.set_title(e->editing_title_, text, style);
    if (status == Status::Ok) e->renderer_->forget(e->editing_title_);
    e->report(status, "Changed the title.");
    return;
  }
  MediaItem item(e->allocator());
  item.kind = MediaKind::Title;
  item.has_video = true;
  item.title = style;
  // (the name is the first line of the text, shortened)
  StringView first = text;
  const uint64_t newline = first.find('\n');
  if (newline != StringView::npos) first = first.first(newline);
  first = first.trimmed();
  if (first.size() > 40) {
    uint64_t cut = 40;
    while (cut > 0 && (static_cast<uint8_t>(first[cut]) & 0xC0) == 0x80) --cut;   // (not in the middle of a character)
    first = first.first(cut);
  }
  if (!item.text.assign(text) || !item.name.assign("Title: ") || !item.name.append(first)) [[unlikely]] {
    e->say(refusal(Status::OutOfMemory));
    return;
  }
  uint32_t id = 0;
  const Status status = e->project_.add_media(util::move(item), &id);
  if (status == Status::Ok) {
    e->project_changed();
    e->bin_.select_item(static_cast<int32_t>(e->project_.media_count()) - 1);
  }
  e->report(status, "Added the title to the bin. Put it on a video track above the clips it goes over.");
}

// --- Clip -------------------------------------------------------------------------------------------------------------------------------

void VideoEditor::split() {
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  if (!clip) return;
  uint32_t second = 0;
  const Status status = project_.split_clip(clip->id, timeline_.playhead(), &second);
  if (status == Status::Ok) timeline_.select_clip(second);
  report(status, status == Status::Ok ? "Split the clip at the playhead." : nullptr);
}

void VideoEditor::detach_audio() {
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  if (!clip) return;
  uint32_t audio = 0;
  const Status status = project_.detach_audio(clip->id, &audio);
  report(status, status == Status::Ok ? "The sound is on an audio track of its own now; the video clip is muted." : nullptr);
}

void VideoEditor::toggle_clip_mute() {
  UiGuard lock(this);
  const Clip* clip = selected_clip();
  if (clip) report(project_.set_muted(clip->id, !clip->muted), nullptr);
}

void VideoEditor::close_gap() {
  UiGuard lock(this);
  report(project_.close_gap(timeline_.current_track(), timeline_.playhead()), "Closed the gap.");
}

// --- Timeline ---------------------------------------------------------------------------------------------------------------------------

void VideoEditor::set_in() {
  UiGuard lock(this);
  timeline_.set_zone_in(timeline_.playhead());
  say("The zone starts here. Set its end with Set Out Point (O).");
}

void VideoEditor::set_out() {
  UiGuard lock(this);
  timeline_.set_zone_out(timeline_.playhead());
  say(timeline_.has_zone() ? StringView("The zone ends here. File > Export can export only the zone.") : StringView());
}

void VideoEditor::clear_zone() {
  UiGuard lock(this);
  timeline_.clear_zone();
}

void VideoEditor::add_guide() {
  UiGuard lock(this);
  String text(allocator());
  if (!TimelineView::format_timecode(project_, timeline_.playhead(), &text)) [[unlikely]] return;
  report(project_.add_guide(timeline_.playhead(), text.view()), "Added a guide at the playhead.");
}

void VideoEditor::remove_guide() {
  UiGuard lock(this);
  for (uint32_t i = 0; i < project_.guide_count(); ++i)
    if (project_.guide(i).frame == timeline_.playhead()) {
      report(project_.remove_guide(i), "Removed the guide.");
      return;
    }
}

void VideoEditor::add_track(TrackKind kind) {
  UiGuard lock(this);
  // A video track goes on top of the video tracks, an audio track under the audio tracks.
  uint32_t at = 0;
  if (kind == TrackKind::Audio) at = project_.track_count();
  uint32_t id = 0;
  const Status status = project_.insert_track(at, kind, &id);
  if (status == Status::Ok) timeline_.set_current_track(at);
  report(status, kind == TrackKind::Video ? "Added a video track on top." : "Added an audio track at the bottom.");
}

void VideoEditor::remove_track() {
  UiGuard lock(this);
  const uint32_t track = timeline_.current_track();
  if (track >= project_.track_count() || project_.track_count() < 2) return;
  const bool had_clips = project_.track(track).clips.count() != 0;
  report(project_.remove_track(track), had_clips ? "Removed the track and its clips. Undo brings them back." : "Removed the track.");
}

void VideoEditor::toggle_track(uint32_t which) {
  UiGuard lock(this);
  const uint32_t index = timeline_.current_track();
  if (index >= project_.track_count()) return;
  const Track& t = project_.track(index);
  if (which == 1 && t.kind != TrackKind::Video) return;
  report(project_.set_track_flags(index, which == 0 ? !t.muted : t.muted, which == 1 ? !t.hidden : t.hidden, which == 2 ? !t.locked : t.locked), nullptr);
}

// --- Project ----------------------------------------------------------------------------------------------------------------------------

void VideoEditor::set_settings(const ProjectSettings& settings) {
  UiGuard lock(this);
  if (settings == project_.settings()) return;
  stop_player();
  playing_ = false;
  const Status status = project_.set_settings(settings);
  if (status == Status::Ok) {
    renderer_ = UniquePointer<videoedit::Renderer>::make(allocator(), allocator(), services_);   // (titles are drawn for the new size)
    preview_frame_ = -1;
  }
  report(status, "Changed the project's settings. Clips keep their frames: at another frame rate they last longer or shorter.");
  layout();
}

void VideoEditor::set_size(uint32_t index) {
  if (index >= kSizeCount) return;
  ProjectSettings s = project_.settings();
  s.width = kSizes[index].width;
  s.height = kSizes[index].height;
  set_settings(s);
}

void VideoEditor::set_rate(uint32_t index) {
  if (index >= kRateCount) return;
  ProjectSettings s = project_.settings();
  s.fps_num = kRates[index].num;
  s.fps_den = kRates[index].den;
  set_settings(s);
}

void VideoEditor::about() {
  show_about("Video Editor cuts videos, sounds, pictures and titles together on a timeline, with transitions and effects, and exports them as an MP4 video. "
             "It is part of TheoryCraftOS.");
}

// --- Playback ---------------------------------------------------------------------------------------------------------------------------

void VideoEditor::play() {
  UiGuard lock(this);
  if (playing_ || !services_.clock || project_.duration() <= 0 || !ensure_preview_size()) return;
  UniquePointer<Player> player = UniquePointer<Player>::make(allocator(), allocator(), services_);
  String xml(allocator());
  if (!player || !project_.to_xml(&xml) || player->project.from_xml(xml.view()) != Status::Ok || !player->canvas.resize(preview_pixels_.count()) ||
      !player->shared.resize(preview_pixels_.count()) || !player->sound.resize(2048)) [[unlikely]] {
    say(refusal(Status::OutOfMemory));
    return;
  }
  Player& p = *player;
  p.clock = services_.clock;
  p.width = preview_.width;
  p.height = preview_.height;
  // From the playhead to the end (or to the end of the zone, when the playhead is in it); at the end, from the start.
  int64_t from = timeline_.playhead();
  const int64_t end = timeline_.has_zone() && from >= timeline_.zone_in() && from < timeline_.zone_out() ? timeline_.zone_out() : project_.duration();
  if (from >= end) from = timeline_.has_zone() && end == timeline_.zone_out() ? timeline_.zone_in() : 0;
  p.start = from;
  p.end = end;
  p.first_sample = p.next_sample = videoedit::sample_of_frame(p.project, from);
  if (mixer_) {
    audio::StreamFormat format;
    format.sample_rate = project_.settings().sample_rate;
    format.channels = 2;
    format.type = audio::SampleType::S16;
    p.stream = mixer_->open_stream(format);
    if (p.stream) p.stream->set_label("Video Editor");
  }
  p.start_us = services_.clock->now_us();
  player_ = util::move(player);
  playing_ = true;
  if (kernel::running()) {
    player_thread_ = kernel::spawn(&VideoEditor::player_main, player_.get(), "video-editor-play");
    if (!player_thread_) [[unlikely]] {
      player_ = UniquePointer<Player>();
      playing_ = false;
      say("Playback could not be started: the system has no thread to spare. Try again.");
      return;
    }
  }
  const auto& s = project_.settings();
  monitor_.set_playing(true, uint64_t{1000000} * s.fps_den / s.fps_num);
  update_tools();
}

void VideoEditor::player_main(void* self) {
  auto* p = static_cast<Player*>(self);
  while (!__atomic_load_n(&p->stop, __ATOMIC_ACQUIRE)) {
    if (!p->step()) break;
    kernel::sleep_us(2000);
  }
  __atomic_store_n(&p->done, true, __ATOMIC_RELEASE);
}

void VideoEditor::stop_player() {
  if (player_) {
    __atomic_store_n(&player_->stop, true, __ATOMIC_RELEASE);
    if (player_thread_) kernel::join(player_thread_);   // (the player never waits for the window: this cannot hang)
    player_thread_ = nullptr;
    if (player_->stream) {
      player_->stream->flush();
      player_->stream->close();
    }
    player_ = UniquePointer<Player>();
  }
  if (playing_) monitor_.set_playing(false, 0);
  playing_ = false;
}

void VideoEditor::pause() {
  UiGuard lock(this);
  if (!playing_) return;
  stop_player();
  preview_frame_ = -1;
  render_preview();
  update_time();
  update_tools();
}

bool VideoEditor::pull_playback() {
  UiGuard lock(this);
  if (!playing_ || !player_) return false;
  Player& p = *player_;
  if (!player_thread_ && !__atomic_load_n(&p.done, __ATOMIC_ACQUIRE) && !p.step()) __atomic_store_n(&p.done, true, __ATOMIC_RELEASE);   // (no threads: the tests)
  int64_t frame = -1;
  {
    kernel::ScopedMutex guard(p.mutex);
    if (p.fresh && preview_pixels_.count() == p.shared.count()) {
      for (uint64_t i = 0; i < p.shared.count(); ++i) preview_pixels_[i] = p.shared[i];
      frame = p.shared_frame;
      p.fresh = false;
    }
  }
  if (frame >= 0) {
    timeline_.set_playhead(frame);
    monitor_.set_picture(&preview_);
    preview_frame_ = frame;
    preview_revision_ = project_.revision();
    update_time();
  }
  if (!__atomic_load_n(&p.done, __ATOMIC_ACQUIRE)) return true;
  const int64_t end = p.end;
  stop_player();
  timeline_.set_playhead(end);
  preview_frame_ = -1;
  render_preview();
  update_time();
  update_tools();
  return false;
}

// --- Export -----------------------------------------------------------------------------------------------------------------------------

void VideoEditor::ask_export() {
  UiGuard lock(this);
  if (!fs_ || !manager() || project_.duration() <= 0) return;   // (the menu item is disabled then)
  if (exporting()) {
    say("An export is running. Wait for it to end, or stop it with File > Stop Export.");
    return;
  }
  // The video is named after the project and goes to the user's videos.
  String path(allocator());
  StringView name = document_name();
  static constexpr StringView kProjectExtensions[] = {".tcvideo", ".kdenlive", ".mlt"};
  for (const StringView& ext : kProjectExtensions)
    if (has_extension(name, ext)) name = name.first(name.size() - ext.size());
  bool ok = path.assign(filesystem::layout::kVideo) && path.push_back('/') && path.append(name) && path.append(".mp4");
  if (!this->path().empty()) {
    const uint64_t slash = this->path().rfind('/');
    ok = path.assign(this->path().first(slash == StringView::npos ? 0 : slash)) && path.push_back('/') && path.append(name) && path.append(".mp4");
  }
  if (!ok) [[unlikely]] return;
  const ProjectSettings& s = project_.settings();
  String summary(allocator()), size(allocator()), rate(allocator()), length(allocator());
  static_cast<void>(size.append_uint(s.width) && size.append(" x ") && size.append_uint(s.height));
  static_cast<void>(rate.append_uint((s.fps_num + s.fps_den / 2) / s.fps_den));
  static_cast<void>(TimelineView::format_timecode(project_, project_.duration(), &length));
  format_message(&summary, "The project is %1 pixels at %2 frames a second, and lasts %3.", size.view(), rate.view(), length.view());
  if (!export_dialog_.show(*manager(), path.view(), timeline_.has_zone(), summary.view(), {&VideoEditor::on_export_picked, this}))
    say("The Export dialog is already open.");
}

void VideoEditor::on_export_picked(void* self, Control&) {
  auto* e = static_cast<VideoEditor*>(self);
  if (!e->export_dialog_.accepted()) return;
  String path(e->allocator());
  if (!path.assign(e->export_dialog_.path())) [[unlikely]] return;
  static_cast<void>(e->start_export(path.view(), e->export_dialog_.settings(), e->export_dialog_.zone()));
}

bool VideoEditor::start_export(StringView requested, const ExportSettings& wanted, bool zone) {
  UiGuard lock(this);
  String path(allocator());
  if (!fs_ || exporting() || !normalize(requested, &path) || path.empty()) return false;
  const StringView name = name_of(path.view());
  if (is_project_name(path.view())) {
    notify(NoticeKind::Error, "\"%1\" is the name of a project file. Export to a name that ends in .mp4 or .wav.", name);
    return false;
  }
  ExportSettings settings = wanted;
  settings.first = zone && timeline_.has_zone() ? timeline_.zone_in() : 0;
  settings.end = zone && timeline_.has_zone() ? timeline_.zone_out() : 0;
  UniquePointer<IFile> file;
  const FileStatus opened = fs_->open_file(path.view(), OpenMode::CreateTruncate, &file);
  if (opened != FileStatus::Ok || !file) {
    notify(NoticeKind::Error, "\"%1\" could not be written. %2", name, file_advice(opened, true));
    return false;
  }
  UniquePointer<ExportJob> job = UniquePointer<ExportJob>::make(allocator(), allocator(), services_, util::move(file));
  if (!job || !job->path.assign(path.view())) [[unlikely]] {
    notify(NoticeKind::Error, "\"%1\" could not be written. %2", name, file_advice(FileStatus::OutOfMemory, true));
    return false;
  }
  const ExportStatus began = job->exporter.begin(project_, settings);
  if (began != ExportStatus::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be exported: %2", name, videoedit::export_status_text(began));
    return false;
  }
  job->total = job->exporter.frame_count();
  export_job_ = util::move(job);
  __atomic_store_n(&export_stop_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&export_running_, true, __ATOMIC_RELEASE);
  export_done_frames_ = 0;
  progress_.set_maximum(static_cast<uint64_t>(export_job_->total > 0 ? export_job_->total : 1));
  progress_.set_value(0);
  progress_.set_visible(true);
  status_bar_.layout();
  String message(allocator());
  format_message(&message, "Exporting \"%1\"... You can go on working; File > Stop Export ends it.", name);
  say(message.view());
  update_tools();
  if (kernel::running()) {
    // (the thread cannot report before this returns: that needs the window's lock, which is held here)
    export_job_->threaded = true;
    export_thread_ = kernel::spawn(&VideoEditor::export_main, this, "video-editor-export");
    if (export_thread_) return true;
    export_job_->threaded = false;
  }
  export_main(this);   // (no threads: here and now)
  return true;
}

// The export's thread. It never waits for the window: progress is shown only when the window's lock is free at once, and the end is
// reported when the lock can be had (or not at all, when the window is going away).
void VideoEditor::export_main(void* self) {
  auto* e = static_cast<VideoEditor*>(self);
  ExportJob& job = *e->export_job_;
  const bool threaded = job.threaded;
  ExportStatus status = ExportStatus::Ok;
  uint64_t shown = 0;
  while (!job.exporter.done()) {
    if (__atomic_load_n(&e->export_stop_, __ATOMIC_ACQUIRE)) break;
    status = job.exporter.step();
    if (status != ExportStatus::Ok) break;
    __atomic_store_n(&job.done_frames, job.exporter.frames_done(), __ATOMIC_RELEASE);
    const uint64_t frames = static_cast<uint64_t>(job.exporter.frames_done());
    if (threaded && frames - shown >= 5) {
      Window* w = e->window();
      if (w && w->ui_mutex().try_lock()) {
        e->progress_.set_value(frames);
        w->ui_mutex().unlock();
        shown = frames;
      }
    }
  }
  job.status = status;
  if (status == ExportStatus::Ok && job.exporter.done()) {
    if (job.sink.file().flush() != FileStatus::Ok) job.status = ExportStatus::WriteFailed;
  }
  __atomic_store_n(&job.finished, true, __ATOMIC_RELEASE);
  if (!threaded) {
    e->export_finished();
    return;
  }
  // Report the end in the window, unless it is going away.
  for (;;) {
    if (__atomic_load_n(&job.abandoned, __ATOMIC_ACQUIRE)) return;
    Window* w = e->window();
    if (!w) {
      e->export_finished();
      return;
    }
    if (w->ui_mutex().try_lock()) {
      e->export_finished();
      w->ui_mutex().unlock();
      return;
    }
    kernel::sleep_us(5000);
  }
}

void VideoEditor::export_finished() {
  if (!export_job_) return;
  ExportJob& job = *export_job_;
  const bool stopped = __atomic_load_n(&export_stop_, __ATOMIC_ACQUIRE) && !job.exporter.done();
  export_done_frames_ = job.exporter.frames_done();
  export_result_ = job.status;
  String path(allocator());
  static_cast<void>(path.assign(job.path.view()));
  const uint32_t missing = job.exporter.missing();
  progress_.set_visible(false);
  status_bar_.layout();
  if (export_thread_) kernel::detach(export_thread_);   // (it ends by itself once this returns)
  export_thread_ = nullptr;
  export_job_ = UniquePointer<ExportJob>();
  if (fs_) fs_->flush();
  __atomic_store_n(&export_running_, false, __ATOMIC_RELEASE);
  const StringView name = name_of(path.view());
  if (stopped) {
    if (fs_) static_cast<void>(fs_->remove(path.view()));   // (half a video is no use to anybody)
    say("Stopped the export. The unfinished file was deleted.");
  } else if (export_result_ != ExportStatus::Ok) {
    if (fs_) static_cast<void>(fs_->remove(path.view()));
    notify(NoticeKind::Error, "\"%1\" could not be exported: %2", name, videoedit::export_status_text(export_result_));
  } else {
    String message(allocator());
    format_message(&message, missing ? "Exported \"%1\". Some media could not be read and were left out: check the clips marked missing." : "Exported \"%1\".", name);
    say(message.view());
  }
  update_tools();
}

bool VideoEditor::close_requested() {
  if (exporting()) {
    notify(NoticeKind::Warning, "An export is running, and closing the window would end it. Wait for it to finish, or stop it with File > Stop Export first.");
    return false;
  }
  return DocumentFrame::close_requested();
}

void VideoEditor::stop_export() {
  UiGuard lock(this);
  if (!exporting()) return;
  __atomic_store_n(&export_stop_, true, __ATOMIC_RELEASE);
  say("Stopping the export...");
}

// --- Files ------------------------------------------------------------------------------------------------------------------------------

void VideoEditor::carry_out(Next next, StringView path) {
  if (next == Next::New) start_new();
  else if (next == Next::Open) show_open_dialog();
  else if (next == Next::OpenFile) read_document(path);
}

void VideoEditor::start_new() {
  UiGuard lock(this);
  stop_player();
  if (project_.reset() != Status::Ok) say("There is not enough memory for a new project.");
  else say("New project.");
  copied_ = CopiedClip();
  last_report_.clear();
  name_new_document();
  timeline_.clear_zone();
  timeline_.set_playhead(0);
  timeline_.select_clip(0);
  renderer_->sources().clear();
  project_changed();
}

bool VideoEditor::new_project() {
  if (!ready_for(Next::New)) return false;
  start_new();
  return true;
}

void VideoEditor::ask_open() {
  if (!can_open() || !manager()) return;
  if (ready_for(Next::Open)) show_open_dialog();
}

void VideoEditor::show_open_dialog() {
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kVideo, ".tcvideo", false, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kFilters, kFilterCount, start.view(), {&VideoEditor::on_open_picked, this}))
    say("The Open dialog is already open for another window.");
}

void VideoEditor::ask_save_as() {
  if (!can_open() || !manager()) {
    save_abandoned();
    return;
  }
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kVideo, ".tcvideo", true, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save As", kFilters, kFilterCount, start.view(), {&VideoEditor::on_save_picked, this})) {
    save_abandoned();
    say("The Save As dialog is already open for another window.");
  }
}

void VideoEditor::on_open_picked(void* self, Control&) {
  auto* e = static_cast<VideoEditor*>(self);
  if (e->dialog_->accepted()) e->read_document(e->dialog_->selected_path());
}

void VideoEditor::on_save_picked(void* self, Control&) {
  auto* e = static_cast<VideoEditor*>(self);
  if (e->dialog_->accepted()) e->write_document(e->dialog_->selected_path());
  else e->save_abandoned();
}

void VideoEditor::on_drop(StringView text, int32_t, int32_t, const Control*) {
  // A project dropped on the window is opened; a video, sound or picture goes into the bin.
  if (is_project_name(text)) static_cast<void>(open_file(text));
  else static_cast<void>(add_media_file(text));
}

bool VideoEditor::open_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested, &path) || path.empty()) return false;
  if (!fs_) {
    say("There is no disk to open files from.");
    return false;
  }
  if (is_media_name(path.view()) && !is_project_name(path.view())) return add_media_file(path.view()) != 0;
  if (!ready_for(Next::OpenFile, path.view())) return false;
  return read_document(path.view());
}

bool VideoEditor::read_document(StringView path) {
  UiGuard lock(this);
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
    notify(NoticeKind::Error, "\"%1\" is too large to be a video project. Video Editor opens project files of up to 64 MB.", name);
    return false;
  }
  ByteBuffer bytes(allocator());
  uint64_t got = 0;
  if (!bytes.append_unwritten(size)) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(FileStatus::OutOfMemory, false));
    return false;
  }
  status = size ? file->read(0, bytes.writable_view(), &got) : FileStatus::Ok;
  if (status != FileStatus::Ok || got != size) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status != FileStatus::Ok ? status : FileStatus::IoError, false));
    return false;
  }
  stop_player();
  const ConstByteView data = bytes.view();
  const bool kdenlive = videoedit::kdenlive::is_project_name(path);
  videoedit::kdenlive::Report report(allocator());
  Status read = Status::Ok;
  if (kdenlive) {
    // A Kdenlive project is read into a project of its own first: the one open now stays as it was if the file cannot be read.
    Project imported(allocator());
    String xml(allocator());
    read = videoedit::kdenlive::read(bytes_as_text(data), folder_of(path), &services_, &imported, &report);
    if (read == Status::Ok) read = imported.to_xml(&xml) ? project_.from_xml(xml.view()) : Status::OutOfMemory;
  } else {
    read = project_.from_xml(bytes_as_text(data));
  }
  if (read != Status::Ok) {
    if (read == Status::BadFile && kdenlive)
      notify(NoticeKind::Error, "\"%1\" is not a Kdenlive project, or it is damaged or holds nothing Video Editor can use. Video Editor cannot open it.", name);
    else if (read == Status::BadFile) notify(NoticeKind::Error, "\"%1\" is not a video project, or it is damaged. Video Editor cannot open it.", name);
    else notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(FileStatus::OutOfMemory, false));
    return false;
  }
  renderer_->sources().clear();
  copied_ = CopiedClip();
  name_document(path);
  timeline_.clear_zone();
  timeline_.set_playhead(0);
  timeline_.select_clip(0);
  timeline_.set_current_track(0);
  project_changed();
  focus_timeline();
  // Media whose files are gone are named, so the user knows why they are black.
  uint32_t gone = 0;
  for (uint32_t i = 0; i < project_.media_count(); ++i) {
    const MediaItem& m = project_.media_at(i);
    filesystem::DirectoryEntry entry;
    if (!m.path.empty() && fs_->stat(m.path.view(), &entry) != FileStatus::Ok) ++gone;
  }
  String message(allocator());
  if (report.count()) {
    // What could not be carried over from Kdenlive is said, not dropped in silence.
    String lines(allocator());
    static_cast<void>(report.text(&lines));
    notify(NoticeKind::Warning, "\"%1\" was opened. Some of it is different in Video Editor:\n%2", name, lines.view());
    static_cast<void>(last_report_.assign(lines.view()));
  } else {
    last_report_.clear();
  }
  if (gone) {
    String count(allocator());
    count.append_uint(gone);
    format_message(&message, "Opened \"%1\". %2 of its media files are missing: their clips are left out until the files are back where they were.", name, count.view());
  } else {
    format_message(&message, "Opened \"%1\".", name);
  }
  say(message.view());
  return true;
}

bool VideoEditor::save_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested.empty() ? this->path() : requested, &path) || path.empty()) {
    ask_save_as();
    return false;
  }
  return write_document(path.view());
}

bool VideoEditor::write_document(StringView path) {
  UiGuard lock(this);
  if (!fs_) {
    save_abandoned();
    say("There is no disk to save files on.");
    return false;
  }
  String xml(allocator());
  const bool kdenlive = videoedit::kdenlive::is_project_name(path);
  videoedit::kdenlive::Report report(allocator());
  const bool made = kdenlive ? videoedit::kdenlive::write(project_, folder_of(path), &xml, &report) == Status::Ok : project_.to_xml(&xml);
  if (!made) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(FileStatus::OutOfMemory, true));
    return false;
  }
  UniquePointer<IFile> file;
  FileStatus status = fs_->open_file(path, OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == FileStatus::Ok && !xml.empty()) status = file->write(0, text_as_bytes(xml.view()), &written);
  if (status == FileStatus::Ok) status = file->flush();
  file.reset();
  if (status != FileStatus::Ok) {
    save_abandoned();
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(status, true));
    return false;
  }
  fs_->flush();
  String saved(allocator());
  saved.assign(path);
  name_document(saved.view());
  project_.mark_saved();
  String message(allocator());
  format_message(&message, kdenlive ? StringView("Saved \"%1\" as a Kdenlive project.") : StringView("Saved \"%1\"."), document_name());
  say(message.view());
  if (kdenlive && report.count()) {
    // What Kdenlive shows differently is said - once for the same list, not at every save.
    String lines(allocator());
    static_cast<void>(report.text(&lines));
    if (!lines.equals(last_report_.view())) {
      notify(NoticeKind::Information, "\"%1\" is saved. Kdenlive will show some of it differently:\n%2", document_name(), lines.view());
      static_cast<void>(last_report_.assign(lines.view()));
    }
  }
  document_saved();
  return true;
}

// --- Keys and the tool bar --------------------------------------------------------------------------------------------------------------

void VideoEditor::tool_clicked(uint32_t index) {
  switch (index) {
    case 0: ask_open(); break;
    case 1: ask_media(); break;
    case 2: split(); break;
    case 3: go_start(); break;
    case 4: frame_back(); break;
    case 5: toggle_play(); break;
    case 6: frame_on(); break;
    case 7: go_end(); break;
    case 8: ask_export(); break;
    default: break;
  }
  if (index >= 2 && index <= 7) focus_timeline();
}

bool VideoEditor::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  const bool shift = (args.modifiers & hardware::modifier::kShift) != 0;
  const bool alt = (args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) != 0;
  if (args.modifiers & hardware::modifier::kControl) {
    switch (args.usage) {
      case key::kA + 13: new_project(); return true;            // N
      case key::kA + 14: ask_open(); return true;               // O
      case key::kA + 18:                                        // S
        if (shift) ask_save_as();
        else if (can_save()) save_file();
        return true;
      case key::kA + 4: ask_export(); return true;              // E
      case key::kA + 8: ask_media(); return true;               // I
      case key::kA + 19: new_title(); return true;              // T
      case key::kA + 10: split(); return true;                  // K
      case key::kA + 25:                                        // Z (with Shift: redo)
        if (shift) redo();
        else undo();
        return true;
      case key::kA + 24: redo(); return true;                   // Y
      case key::kA + 23: cut(); return true;                    // X
      case key::kA + 2: copy(); return true;                    // C
      case key::kA + 21: paste(); return true;                  // V
      case 0x27: zoom_fit(); return true;                       // 0
      case 0x2E: zoom_in(); return true;                        // =
      case 0x2D: zoom_out(); return true;                       // -
      default: break;
    }
    return Frame::on_key(args);
  }
  if (alt && args.usage == key::kEnter) {
    clip_properties();
    return true;
  }
  // (the single keys are for the timeline, the bin and the monitor: in a box of the properties they are typing)
  const bool in_properties = window() && inside(&props_panel_, window()->focus());
  if (!alt && in_properties && args.usage != key::kF1 + 5) return Frame::on_key(args);
  if (!alt) {
    switch (args.usage) {
      case key::kSpace: toggle_play(); return true;
      case key::kA + 8: set_in(); return true;                  // I
      case key::kA + 14: set_out(); return true;                // O
      case key::kA + 6: add_guide(); return true;               // G
      case key::kF1 + 1:                                        // F2
        rename_media();
        return true;
      case key::kDelete:
        if (shift) ripple_erase();
        else erase();
        return true;
      case key::kF1 + 5: {                                      // F6: around the parts of the window
        Control* const stops[] = {&bin_, &timeline_, properties_shown_ ? static_cast<Control*>(&position_) : nullptr, &open_};
        constexpr uint32_t kStops = sizeof(stops) / sizeof(stops[0]);
        const uint32_t at = bin_.focused() ? 0 : timeline_.focused() ? 1 : in_properties ? 2 : 3;
        Control* next = nullptr;
        for (uint32_t step = 1; step < kStops && !next; ++step) next = stops[shift ? (at + kStops - step) % kStops : (at + step) % kStops];
        if (Window* w = window(); w && next) w->set_focus(next);
        return true;
      }
      default: break;
    }
  }
  return Frame::on_key(args);
}

}  // namespace desktop
