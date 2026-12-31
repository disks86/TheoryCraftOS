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

// Remembering the windows across a shutdown: save_session() writes what is open to the system database (see SessionStore), restore_session() opens
// it all again, in the same places, with the same tabs and the files they had open.
#include "Desktop/Desktop.hpp"
#include "Desktop/SessionStore.hpp"

namespace desktop {

using gui::Frame;
using gui::TabFrame;

namespace {

struct KindName {
  uint8_t kind;
  const char* name;
};
const KindName kKinds[] = {
    {Desktop::kAppExplorer, "explorer"}, {Desktop::kAppEditor, "editor"}, {Desktop::kAppPaint, "paint"},   {Desktop::kAppTerminal, "terminal"},
    {Desktop::kAppMedia, "media"},       {Desktop::kAppSheet, "sheet"},   {Desktop::kAppDatabase, "database"}, {Desktop::kAppBrowser, "browser"},
    {Desktop::kAppCalculator, "calculator"},
    {Desktop::kAppCalendar, "calendar"},
    {Desktop::kAppTodo, "todo"},
    {Desktop::kAppEmail, "email"},
    {Desktop::kAppAppManager, "appman"},
    {Desktop::kAppAssistant, "assistant"},
    {Desktop::kAppMaps, "maps"},
    {Desktop::kAppBible, "bible"},
    {Desktop::kAppKnowledge, "knowledge"},
    {Desktop::kAppEducation, "education"},
    {Desktop::kAppWriter, "writer"},
    {Desktop::kAppPresenter, "presenter"},
    {Desktop::kAppVideoEditor, "videoeditor"},
    {Desktop::kAppModelEditor, "modeleditor"},
    {Desktop::kAppAudioEditor, "audioeditor"},
    {Desktop::kAppPdf, "pdf"},
    {Desktop::kAppTransfer, "transfer"},
    {Desktop::kAppRemote, "remote"},
};

const char* kind_name(uint8_t kind) {
  for (const KindName& k : kKinds)
    if (k.kind == kind) return k.name;
  return nullptr;
}

uint8_t kind_from_name(StringView name) {
  for (const KindName& k : kKinds)
    if (name.equals(k.name)) return k.kind;
  return Desktop::kAppNone;
}

const char* state_name(Frame::State state) {
  return state == Frame::State::Maximized ? "maximized" : state == Frame::State::Minimized ? "minimized" : "normal";
}
Frame::State state_from_name(StringView name) {
  return name.equals("maximized") ? Frame::State::Maximized : name.equals("minimized") ? Frame::State::Minimized : Frame::State::Normal;
}

const char* dock_name(Frame::Dock dock) {
  switch (dock) {
    case Frame::Dock::Left: return "left";
    case Frame::Dock::Right: return "right";
    case Frame::Dock::Top: return "top";
    case Frame::Dock::Bottom: return "bottom";
    default: return "none";   // (a tiled window is remembered as a free one)
  }
}
Frame::Dock dock_from_name(StringView name) {
  return name.equals("left") ? Frame::Dock::Left : name.equals("right") ? Frame::Dock::Right : name.equals("top") ? Frame::Dock::Top : name.equals("bottom") ? Frame::Dock::Bottom : Frame::Dock::None;
}

// Files on network shares are not reopened at start-up: the network may not be there yet, and asking for a login or waiting for a server is not
// what a restart should do.
bool on_network_share(StringView path) {
  StringView p = path;
  while (p.starts_with('/')) p = p.without_prefix(1);
  const uint64_t slash = p.find('/');
  const StringView first = slash == StringView::npos ? p : p.first(slash);
  return first.equals_ignore_case(FileExplorer::kNetworkFolder) || first.equals_ignore_case(FileExplorer::kNfsFolder) || first.equals_ignore_case(FileExplorer::kSftpFolder) ||
         first.equals_ignore_case(FileExplorer::kFtpsFolder);
}

// The file or folder a tab shows ("" if none or not worth remembering).
StringView tab_path(Frame* tab) {
  StringView path;
  switch (tab->app_kind()) {
    case Desktop::kAppExplorer: path = static_cast<FileExplorer*>(tab)->path(); break;
    case Desktop::kAppEditor: path = static_cast<Notepad*>(tab)->path(); break;
    case Desktop::kAppPaint: path = static_cast<Paint*>(tab)->path(); break;
    case Desktop::kAppSheet: path = static_cast<Spreadsheet*>(tab)->path(); break;
    case Desktop::kAppWriter: path = static_cast<WordProcessor*>(tab)->path(); break;
    case Desktop::kAppPresenter: path = static_cast<Presenter*>(tab)->path(); break;
    case Desktop::kAppVideoEditor: path = static_cast<VideoEditor*>(tab)->path(); break;
    case Desktop::kAppModelEditor: path = static_cast<ModelEditor*>(tab)->path(); break;
    case Desktop::kAppAudioEditor: path = static_cast<AudioEditor*>(tab)->path(); break;
    case Desktop::kAppPdf: path = static_cast<PdfViewer*>(tab)->path(); break;
    case Desktop::kAppBrowser: path = static_cast<WebBrowser*>(tab)->address(); break;
    default: break;   // the media player would start playing; a terminal has no file
  }
  return on_network_share(path) ? StringView() : path;
}

// The files the queries of a Database window show, one on a line, without those that are not worth remembering.
bool database_paths(const DatabaseQuery& window, String* out) {
  String all(out->allocator());
  out->clear();
  if (!window.open_paths(&all)) [[unlikely]] return false;
  for (StringView rest = all.view(); !rest.empty();) {
    const uint64_t end = rest.find('\n');
    const StringView path = end == StringView::npos ? rest : rest.first(end);
    rest = end == StringView::npos ? StringView() : rest.substr(end + 1);
    if (on_network_share(path)) continue;
    if (!((out->empty() || out->push_back('\n')) && out->append(path))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

uint32_t Desktop::save_session() {
  if (bible_.manager()) bible_.save_settings();   // (the place it is open at; a closed window has saved it)
  if (!sessions_) return 0;
  uint32_t saved = 0;
  window_.locked([&] {
    // The windows from the bottom of the stack up, so that opening them in this order stacks them the same way.
    List<Frame*> stack(allocator_);
    for (uint32_t i = 0; i < windows_.window_count(); ++i) {
      Frame* f = windows_.window_at(i);
      if (!f || f->modal() || !stack.push_back(f)) continue;
      for (uint64_t k = stack.count() - 1; k > 0 && windows_.stacking_index(stack[k]) < windows_.stacking_index(stack[k - 1]); --k) {
        Frame* swap = stack[k];
        stack[k] = stack[k - 1];
        stack[k - 1] = swap;
      }
    }
    if (!sessions_->begin()) return;
    bool ok = true;
    uint32_t count = 0;
    for (uint64_t i = 0; i < stack.count() && ok; ++i) {
      Frame* f = stack[i];
      TabFrame* tabs = f->as_tabs();
      const char* kind = nullptr;
      if (tabs && tabs->tab_count() > 0) kind = "tabs";
      else if (f == &computer_manager_) kind = "computer-manager";
      else if (f == &graphics_test_) kind = "graphics-test";
      if (!kind) continue;   // dialogs and the like
      const gui::Rect2D b = f->normal_bounds();
      const int32_t selected = tabs ? tabs->index_of(tabs->selected()) : 0;
      ok = sessions_->add_window(kind, b.x, b.y, b.width, b.height, state_name(f->state()), state_name(f->state_before_minimize()), dock_name(f->docked()),
                                 selected < 0 ? 0 : static_cast<uint32_t>(selected));
      for (uint32_t t = 0; ok && tabs && t < tabs->tab_count(); ++t) {
        Frame* tab = tabs->tab_at(t);
        const char* name = kind_name(tab->app_kind());
        if (!name) continue;
        if (tab->app_kind() == kAppDatabase) {   // (it can show several files, and remembers them all)
          String files(allocator_);
          ok = database_paths(*static_cast<DatabaseQuery*>(tab), &files) && sessions_->add_tab(count, t, name, files.view());
        } else {
          ok = sessions_->add_tab(count, t, name, tab_path(tab));
        }
      }
      ++count;
    }
    if (sessions_->end(ok) && ok) saved = count;
  });
  return saved;
}

namespace {
// The remembered place of a window, adjusted to the screen as it is now (it may be smaller than when the session was saved, or a monitor may be gone):
// the window is made no larger than the work area it is mostly on and moved to lie wholly inside it, so all of it can be seen and reached.
gui::Rect2D fit_to_screen(const gui::WindowManager& windows, gui::Rect2D bounds) {
  gui::Rect2D area = windows.area(0);
  uint64_t best = 0;
  for (uint32_t i = 0; i < windows.area_count(); ++i) {
    const gui::Rect2D a = windows.area(i);
    const int64_t left = bounds.x > a.x ? bounds.x : a.x, top = bounds.y > a.y ? bounds.y : a.y;
    const int64_t right = int64_t{bounds.x} + bounds.width < int64_t{a.x} + a.width ? int64_t{bounds.x} + bounds.width : int64_t{a.x} + a.width;
    const int64_t bottom = int64_t{bounds.y} + bounds.height < int64_t{a.y} + a.height ? int64_t{bounds.y} + bounds.height : int64_t{a.y} + a.height;
    const uint64_t shared = right > left && bottom > top ? static_cast<uint64_t>(right - left) * static_cast<uint64_t>(bottom - top) : 0;
    if (shared > best) {
      best = shared;
      area = a;
    }
  }
  if (area.width == 0 || area.height == 0) return bounds;   // (not laid out yet: the window manager places it later)
  if (bounds.width > area.width) bounds.width = area.width;
  if (bounds.height > area.height) bounds.height = area.height;
  const int32_t max_x = area.x + static_cast<int32_t>(area.width - bounds.width), max_y = area.y + static_cast<int32_t>(area.height - bounds.height);
  bounds.x = bounds.x < area.x ? area.x : bounds.x > max_x ? max_x : bounds.x;
  bounds.y = bounds.y < area.y ? area.y : bounds.y > max_y ? max_y : bounds.y;
  return bounds;
}

// Puts a window where it was: its normal place first, then maximized, docked or minimized the way it was.
void apply_geometry(Frame* window, const gui::Rect2D& bounds, Frame::State state, Frame::State before, Frame::Dock dock) {
  window->set_bounds(bounds);
  const Frame::State shown = state == Frame::State::Minimized ? before : state;
  if (shown == Frame::State::Maximized) window->maximize();
  else if (dock != Frame::Dock::None) window->dock(dock);
  if (state == Frame::State::Minimized) window->minimize();
}
}  // namespace

uint32_t Desktop::save_browser_data() {
  if (!browser_store_) return 0;
  const uint64_t cookies_at = cookie_jar_.version(), storage_at = local_storage_.version(), caches_at = cache_store_.version(), workers_at = service_workers_.version();
  uint64_t now = unix_ms(this);
  if (!browser_store_->save(cookie_jar_, local_storage_, cache_store_, service_workers_, now)) return 0;
  saved_cookie_version_ = cookies_at;
  saved_storage_version_ = storage_at;
  saved_cache_version_ = caches_at;
  saved_worker_version_ = workers_at;
  return cookie_jar_.count() + local_storage_.origin_count();
}

uint32_t Desktop::restore_browser_data() {
  browser_data_restored_ = true;
  if (!browser_store_) return 0;
  uint32_t cookies = 0, items = 0, entries = 0, registrations = 0;
  browser_store_->load(cookie_jar_, local_storage_, cache_store_, service_workers_, unix_ms(this), &cookies, &items, &entries, &registrations);
  saved_cookie_version_ = cookie_jar_.version();
  saved_storage_version_ = local_storage_.version();
  saved_cache_version_ = cache_store_.version();
  saved_worker_version_ = service_workers_.version();
  return cookies + items + entries + registrations;
}

uint32_t Desktop::restore_session() {
  if (!sessions_ || (settings_ && !settings_->get_bool("desktop", "restore_session", true))) return 0;
  UniquePointer<database::IResultSet> windows, tabs;
  if (!sessions_->read(&windows, &tabs) || !windows || !tabs) return 0;
  uint32_t restored = 0;
  window_.locked([&] {
    uint64_t next_tab = 0;
    for (uint64_t w = 0; w < windows->row_count(); ++w) {
      int64_t id = 0, x = 0, y = 0, width = 0, height = 0, selected = 0;
      windows->get_int(w, SessionStore::kWinId, &id);
      windows->get_int(w, SessionStore::kWinX, &x);
      windows->get_int(w, SessionStore::kWinY, &y);
      windows->get_int(w, SessionStore::kWinWidth, &width);
      windows->get_int(w, SessionStore::kWinHeight, &height);
      windows->get_int(w, SessionStore::kWinSelected, &selected);
      if (width < Frame::kMinWidth || height < Frame::kMinHeight || width > 32000 || height > 32000 || x < -32000 || x > 32000 || y < -32000 || y > 32000) width = 0;   // nonsense: the tabs are still opened
      const gui::Rect2D bounds{static_cast<int32_t>(x), static_cast<int32_t>(y), static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
      const Frame::State state = state_from_name(windows->text(w, SessionStore::kWinState));
      const Frame::State before = state_from_name(windows->text(w, SessionStore::kWinBefore));
      const Frame::Dock dock = dock_from_name(windows->text(w, SessionStore::kWinDock));
      const StringView kind = windows->text(w, SessionStore::kWinKind);
      Frame* window = nullptr;
      if (kind.equals("computer-manager")) {
        open_computer_manager();
        window = &computer_manager_;
      } else if (kind.equals("graphics-test")) {
        open_graphics_test();
        window = &graphics_test_;
      } else if (kind.equals("tabs")) {
        TabFrame* host = nullptr;
        for (; next_tab < tabs->row_count(); ++next_tab) {   // the tabs of this window (the rows come in window order)
          int64_t owner = 0;
          tabs->get_int(next_tab, SessionStore::kTabWindow, &owner);
          if (owner < id) continue;
          if (owner > id) break;
          const uint8_t app = kind_from_name(tabs->text(next_tab, SessionStore::kTabKind));
          const StringView path = tabs->text(next_tab, SessionStore::kTabPath);
          Frame* tab = open_app(app, host, path);
          if (tab && !host) host = static_cast<TabFrame*>(tab->host());
        }
        if (host && selected >= 0 && selected < host->tab_count()) host->select_tab(host->tab_at(static_cast<uint32_t>(selected)));
        window = host;
      }
      if (!window) continue;
      if (width > 0) apply_geometry(window, fit_to_screen(windows_, bounds), state, before, dock);
      ++restored;
    }
  });
  return restored;
}

// Opens a program window of kind `app` (as a tab of `into`, or in a window of its own), showing `path` when that is a file or folder that is still
// there. Returns the window of the program, or nullptr.
Frame* Desktop::open_app(uint8_t app, TabFrame* into, StringView path) {
  filesystem::DirectoryEntry entry;
  const bool exists = !path.empty() && fs_ && fs_->stat(path, &entry) == filesystem::Status::Ok;
  const bool is_file = exists && entry.type == filesystem::NodeType::File;
  const bool is_folder = exists && entry.type == filesystem::NodeType::Directory;
  switch (app) {
    case kAppExplorer: {
      FileExplorer* e = open_explorer(into);
      if (e && is_folder) e->open_folder(path);
      return e;
    }
    case kAppEditor: {
      Notepad* n = open_text_editor(into);
      if (n && is_file) n->open_file(path);
      return n;
    }
    case kAppPaint: {
      Paint* p = open_paint(into);
      if (p && is_file) p->open_file(path);
      return p;
    }
    case kAppSheet: {
      Spreadsheet* s = open_spreadsheet(into);
      if (s && is_file) s->open_file(path);
      return s;
    }
    case kAppWriter: {
      WordProcessor* w = open_word_processor(into);
      if (w && is_file) w->open_file(path);
      return w;
    }
    case kAppPresenter: {
      Presenter* p = open_presenter(into);
      if (p && is_file) p->open_file(path);
      return p;
    }
    case kAppVideoEditor: {
      VideoEditor* e = open_video_editor(into);
      if (e && is_file) e->open_file(path);
      return e;
    }
    case kAppModelEditor: {
      ModelEditor* e = open_model_editor(into);
      if (e && is_file) e->open_file(path);
      return e;
    }
    case kAppAudioEditor: {
      AudioEditor* e = open_audio_editor(into);
      if (e && is_file) e->open_file(path);
      return e;
    }
    case kAppPdf: {
      PdfViewer* p = open_pdf_viewer(into);
      if (p && is_file) (void)p->open_file(path);
      return p;
    }
    case kAppDatabase: {
      DatabaseQuery* q = open_database_query(into);
      // One file on a line, the one in front first. (A file that is gone is left out without a word.)
      for (StringView rest = path; q && !rest.empty();) {
        const uint64_t end = rest.find('\n');
        const StringView file = end == StringView::npos ? rest : rest.first(end);
        rest = end == StringView::npos ? StringView() : rest.substr(end + 1);
        if (fs_ && fs_->stat(file, &entry) == filesystem::Status::Ok && entry.type == filesystem::NodeType::File) q->open_file(file);
      }
      if (q) q->select_query(0);
      return q;
    }
    case kAppBrowser: {
      WebBrowser* w = open_web_browser(into);
      if (w && is_file) w->navigate(path);   // (a web address is only shown: the network may not be up yet, and a restart should not go and fetch pages)
      else if (w && !path.empty()) w->show_address(path);
      return w;
    }
    case kAppTerminal: return open_terminal(into);
    case kAppCalculator: return open_calculator(into);
    case kAppCalendar: return open_calendar(into);
    case kAppTodo: return open_todo(into);
    case kAppEmail: return open_email(into);
    case kAppTransfer: return open_transfer_client(into);   // (not connected: a server is only reached when the user asks for it)
    case kAppRemote: return open_remote_desktop(into);      // (not connected either)
    case kAppAppManager: return open_app_manager(into);
    case kAppAssistant: return open_assistant(into);
    case kAppMaps: return open_maps(into);
    case kAppBible: return open_bible(into);
    case kAppKnowledge: return open_knowledge(into);
    case kAppEducation: return open_education(into);
    case kAppMedia:   // (the file is not played again: the window just comes back)
      open_media_player(into);
      return &media_player_;
    default: return nullptr;
  }
}

}  // namespace desktop
