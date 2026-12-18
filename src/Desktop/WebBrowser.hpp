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

// The web browser: a window with a menu bar (File: New Tab, Open Location, Open File, Save Page As, Close; Edit: the clipboard commands of the address box
// or of the field of the page that is being typed in; View: Dark Colors; Go: Back, Forward, Reload, Stop and the pages that were visited; Tools: Run Scripts,
// the cookie settings; Help), a bar with the Back, Forward, Reload and Stop buttons, the address box and Go, the page, and a status bar that says what is
// happening (and where the link under the pointer leads). The title is the page's, then the program's ("Page - Web Browser"). It
// shows HTML pages as browser::Page loads them - a document tree (see dom::Document) that scripts can read and change (see browser::DomBindings), styled
// by CSS from <style>, style attributes and linked stylesheets, with selectors and @media queries answered for the size of the window and the colour
// scheme, drawn as text, headings, lists, tables and links, with its pictures (<img>: PNG, JPEG, GIF - animated too -, BMP, WebP lossless and more), videos (<video>: AVI, MP4 / MOV with H.264, GIF, APNG, Y4M, with sound and a control bar, on the machine's video hardware when it has some) and canvases (<canvas> with the 2D context, drawn by the GPU when the machine has one) in the places the layout gives them - and plain text, from the web (http:// and https://, through the page loader the
// desktop gives it) and from the system's own volumes (a path such as /docs/index.html).
// A click on the page goes to the page as a click event (and follows a link when no script stops it); timers run from tick(); when a script changes the
// page, or the window is resized, the page is drawn again where it was scrolled to.
// Enter in the address box, or Go, opens what is typed; Ctrl+L (or Alt and the access key of "Address:") goes to the address box, F6 goes from the
// address box to the page and back, Alt+Left and Alt+Right are Back and Forward, F5 and Ctrl+R reload, Esc stops a page that is being fetched (in the
// address box it puts the address of the page back), Ctrl+O opens a file, Ctrl+S saves the page (the Downloads folder is offered), Ctrl+W closes the
// tab, F1 shows the help page. Every one of them is a menu item too. A file dragged here from a file explorer is opened.
// A right click on the page shows a menu for the link under the pointer and the page; the Back and Forward buttons list where they would go (the Go
// menu has the same list).
//
// Pages are fetched on the window's handler thread (without one - in tests - right away), so the desktop stays alive while a server thinks; opening
// something while a page is still loading replaces the request that has not started yet. Everything that touches the loaded page runs on that thread.
#pragma once
#include "Browser/IPageLoader.hpp"
#include "Browser/PageHub.hpp"
#include "Browser/ResourcePrefetcher.hpp"
#include "Browser/SessionHistory.hpp"
#include "Browser/Page.hpp"
#include "Rtc/RtcService.hpp"
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/VideoCodec/SystemVideoCodecs.hpp"
#include "Audio/AudioMixer.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/HandlerThread.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Desktop/PageFindBar.hpp"
#include "Gui/Controls/PageView.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Desktop/PictureInPicture.hpp"
#include "Desktop/RefreshPacing.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Utility/Optional.hpp"

namespace desktop {

// The browser's toolbar: buttons docked at the left (and right), and one control that fills what is left wherever it stands among the others. The
// address box so comes before the Go button in the tree - and with that in the Tab order, which follows reading order - although Go is docked at
// the right. (Control::layout() gives a Fill control everything that is left at the moment it is reached.)
class BrowserToolbar final : public gui::Panel {
 public:
  explicit BrowserToolbar(allocators::IAllocator& allocator) : gui::Panel(allocator) {}
  void layout() override;
};

// The address box: a text box that leaves Alt+Left and Alt+Right alone (they are Back and Forward, also while an address is being typed).
class AddressBox final : public gui::TextBox {
 public:
  explicit AddressBox(allocators::IAllocator& allocator) : gui::TextBox(allocator) {}
  bool on_key(const gui::KeyArgs& args) override;
};

// Where the notifications of pages and the questions about their permission go: the desktop shows them as toasts and a dialog (see WebNotifications.hpp). Called from any thread.
class INotificationSink {
 public:
  // The question "may this origin show notifications?" is put to the user: -1 (the answer comes later, through the hub's set_notification_permission()), 0 when it cannot be asked.
  virtual int prompt(StringView origin) = 0;
  virtual uint32_t show(StringView origin, StringView title, StringView body, bool sticky, StringView actions) = 0;
  virtual void close(uint32_t number) = 0;

 protected:
  INotificationSink() = default;
  ~INotificationSink() = default;
};

class WebBrowser : public gui::Frame {
 public:
  static constexpr uint64_t kMaxFileBytes = 4u << 20;
  static constexpr uint32_t kMaxHistory = 100;
  static constexpr uint32_t kMaxStyleSheets = 8;
  static constexpr uint64_t kMaxStyleSheetBytes = 512u << 10;
  static constexpr uint32_t kMaxExternalScripts = 12;
  static constexpr uint64_t kMaxScriptBytes = 1u << 20;
  // A script, style sheet or picture that does not come within this long is given up (the page goes on without it); downloads started ahead of time are waited
  // for no longer than this either.
  static constexpr uint32_t kSubresourceTimeoutMs = 15000;
  // The address of the built-in help page (Help > Help Topics, F1).
  static constexpr const char* kHelpAddress = "about:help";
  // The largest file a form can send.
  static constexpr uint64_t kMaxUploadBytes = 16u << 20;
  // The time of day in milliseconds since 1970 for Date (0 if there is none).
  using UnixClock = uint64_t (*)(void* context);

  explicit WebBrowser(allocators::IAllocator& allocator);
  // Ends the page's thread and the downloads, and waits for them. Before the page loader and what it uses go (Desktop::stop).
  void stop_work();
  // stop_work(), and the page with its scripts goes, with the threads that fetch for it: nothing asks the page loader for anything after this.
  void drop_page();
  ~WebBrowser();

  // Does the file name say it is a web page (.html, .htm)?
  static bool is_page_name(StringView name);

  // The filesystem local pages are read from (nullptr: none). It must outlive the window.
  void set_file_system(filesystem::IFileSystem* fs) { fs_ = fs; }
  // The dialog that File > Open uses (nullptr: none). It must outlive the window.
  void set_file_dialog(FileDialog* dialog) { dialog_ = dialog; }
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; }
  // Where web pages come from (nullptr: none, web addresses then say so). It must outlive the window.
  void set_page_loader(browser::IPageLoader* loader) { loader_ = loader; }
  // The cookies the browser keeps, to share between its windows (without one, the window keeps its own).
  void set_cookie_jar(browser::CookieJar* jar) { shared_jar_ = jar; }
  browser::CookieJar& jar() { return shared_jar_ ? *shared_jar_ : own_jar_; }
  // The localStorage of the browser and the hub that carries events between its pages, to share between its windows (without them the window keeps its own).
  void set_shared_hubs(browser::StorageHub* local, browser::PageHub* hub) {
    shared_local_ = local;
    shared_hub_ = hub;
  }
  // The service workers and the Cache API's storage, to share between the windows (without them pages have no service workers and keep caches of their own).
  void set_service_workers(browser::ServiceWorkerHub* workers, browser::CacheStore* caches) {
    sw_hub_ = workers;
    shared_caches_ = caches;
  }
  // What the browser offers a page that runs on its behalf (a service worker): its network, clock and storage.
  browser::IPageEnvironment& environment() { return env_; }
  void set_clock(UnixClock clock, void* context) { unix_clock_ = clock; unix_clock_context_ = context; }
  // Whether the scripts of pages are run (on by default); the next page loaded (or Reload) takes it.
  void set_scripts_enabled(bool enabled);
  // Whether pages are told the user prefers dark colours (prefers-color-scheme); the page shown follows right away.
  void set_dark(bool dark);
  bool dark() const { return dark_; }
  // The machine's sound mixer, video codecs and clock, for the <video> elements of pages (any may be nullptr: videos then show their poster and say they cannot
  // be played). They must outlive the window.
  void set_media_services(audio::AudioMixer* mixer, hardware::SystemVideoCodecs* codecs, const hardware::IClock* clock) {
    mixer_ = mixer;
    codecs_ = codecs;
    clock_ = clock;
  }
  // Is the canvas of the page drawn by the GPU (as of the last time it was shown)?
  bool canvas_accelerated() const { return canvas_accelerated_; }
  // Called by the desktop's loop with the uptime: runs the timers of the page that are due (on the handler thread).
  void tick(uint64_t uptime_us);
  // The page loaded now (nullptr for text, and before the first page). Use it only from the handler thread.
  browser::Page* live_page() { return live_.get(); }
  bool scripts_enabled() const { return scripts_enabled_; }
  // Cookies of other sites than the page's are neither sent nor kept (off by default).
  void set_block_third_party_cookies(bool block);
  bool block_third_party_cookies() const { return block_third_party_; }
  // Throws away all cookies, and the localStorage of every origin.
  void clear_site_data();
  // What the scripts of the last page printed (console.log and so on, one line each, errors included) and how many of them failed.
  StringView script_log() const { return script_log_.view(); }
  uint32_t script_errors() const { return script_errors_; }

  // Opens what was typed as an address (see browser::normalize_address). False if it is empty. The page is fetched on the handler thread: when
  // this returns the request is only made (without a handler thread the page is already shown).
  bool navigate(StringView typed);
  // Shows the answer to a form posted to `address` (see post_form()).
  bool navigate_post(StringView address, StringView content_type, StringView body) { return post_form(address, content_type, body); }
  bool go_back();
  bool go_forward();
  bool reload();
  // Gives up the page that is being fetched: what comes back is thrown away and the page that was shown stays. False if nothing is loading.
  bool stop();
  // Shows the built-in help page.
  bool show_help() { return navigate(kHelpAddress); }
  // The page shown can be saved as a file (it came from somewhere, and there is a dialog and a disk to save with).
  bool can_save() const { return dialog_ && fs_ && !current_.empty() && saved_.size() > 0; }
  // File > Save Page As: asks for a name (offering the page's, in the Downloads folder) and writes the page as it came.
  void ask_save();
  // The page shown as it came from the server (what Save Page As writes), at most `limit` bytes, appended to *out. False if it is longer
  // or memory ran out. (A VPN's single sign-on reads its token from the final page this way.)
  [[nodiscard]] bool copy_page_source(ByteBuffer* out, uint64_t limit);
  // The header lines of the response the page shown came in ("Name: value\r\n" each, as the server sent them, Set-Cookie included), at
  // most `limit` bytes, appended to *out. Empty for files and built-in pages. False if they are longer or memory ran out. (A VPN's single
  // sign-on whose server answers in headers, such as GlobalProtect's saml-auth-status and prelogin-cookie, reads them this way.)
  [[nodiscard]] bool copy_response_headers(String* out, uint64_t limit);
  bool can_go_back() const { return history_.can_go(-1); }
  bool can_go_forward() const { return history_.can_go(1); }
  // Puts an address in the address box without opening it (a restored session shows it so; the user presses Go).
  void show_address(StringView address);
  // The address of the page shown ("" before the first one).
  StringView address() const { return current_.view(); }
  bool loading() const { return loading_; }

  gui::PageView& page() { return page_; }
  gui::TextBox& address_box() { return address_; }
  gui::Label& address_label() { return address_label_; }
  gui::Button& stop_button() { return stop_; }
  gui::ContextMenu& page_menu() { return page_menu_; }
  gui::MessageDialog& clear_dialog() { return clear_dialog_; }
  gui::Button& back_button() { return back_; }
  gui::ContextMenu& back_menu() { return back_menu_; }
  gui::ContextMenu& forward_menu() { return forward_menu_; }
  gui::MessageDialog& leave_dialog() { return leave_dialog_; }
  gui::Button& forward_button() { return forward_; }
  gui::Button& reload_button() { return reload_; }
  gui::Button& go_button() { return go_; }
  gui::Label& status_label() { return status_; }
  gui::MenuBar& menu_bar() { return menu_; }
  void ask_open();

  // The page view of another program (the Knowledge Base), which embeds this frame in a window of its own (gui::Frame::embed): only the page is seen, no menu, bars
  // or address box, and the keys that belong to those go to the program. Pages come from the page loader alone, never from the system's files, and cannot have
  // more windows, notifications, a microphone or the whole screen.
  struct Viewer {
    // Asked before a page is opened, whoever asks for it - a link, a form, a script (not for Back and Forward): false if the program takes care of the address
    // itself, or nobody does. Called on the page's thread, without the UI lock.
    bool (*open)(void* context, StringView address) = nullptr;
    // Something the program shows has changed: the page, its title, whether it can go back, whether it is loading. On any thread, with the UI lock held.
    void (*changed)(void* context) = nullptr;
    void* context = nullptr;
    StringView blank;      // the page that is shown before the first one (HTML; a constant)
  };
  // Before the window is shown and the first page is opened.
  void set_viewer(const Viewer& viewer);
  // Leaves the page and everything before it: the window starts afresh.
  void close_page() { queue(gone_handler_, *this, true); }
  // Finding words on the page (a bar at the bottom), and how large the page is shown, in percent.
  void show_find() { find_bar_.open(); }
  void find_next(bool forward) { find_bar_.find_next(forward); }
  PageFindBar& find_bar() { return find_bar_; }
  uint32_t zoom() const { return page_.zoom(); }
  void set_zoom(uint32_t percent);
  void zoom_step(bool larger) { set_zoom(gui::PageView::next_zoom(page_.zoom(), larger)); }
  // The keys for these: F3 and Shift+F3, Ctrl with Plus, Minus and 0. False if it is another one.
  bool view_key(const gui::KeyArgs& args);
  // The title of the page shown ("" without one).
  StringView page_title() const { return shown_title_.view(); }
  // What the status bar says: how the last page went.
  StringView status_text() const { return status_text_.view(); }

  // window.open() from a page: the handler opens `address` in another tab / window (and may call set_opened_by_script() on it). Called on the page's thread.
  // `content_type` and `body` are those of the request when a form was posted into the window (content_type empty: a GET of `address`).
  using OpenWindowFn = bool (*)(void* context, WebBrowser& from, StringView address, StringView target, StringView content_type, StringView body);
  // The name of this window (what a link or form with that target, or window.open() of it, shows its page in); empty for one without. Set by the handler.
  void set_window_name(StringView name) { window_name_.assign(name); }
  StringView window_name() const { return window_name_.view(); }
  void set_open_window_handler(OpenWindowFn handler, void* context) {
    open_fn_ = handler;
    open_ctx_ = context;
  }
  // Where the notifications of pages are shown (nullptr: nowhere - pages are not allowed any).
  void set_notification_sink(INotificationSink* sink) { notification_sink_ = sink; }
  // The microphone and speaker WebRTC uses (nullptr: none).
  void set_rtc_audio(rtc::IRtcAudioDevices* devices) {
    rtc_audio_ = devices;
    if (rtc_service_) rtc_service_->set_devices(devices);
  }
  // A window a page opened may be closed by its script (window.close()); one that was not may not.
  void set_opened_by_script(bool opened) { opened_by_script_ = opened; }
  // The list of pages Back / Forward would go to, nearest first (the address of each, or its title once it has been left), at most `limit`.
  uint32_t history_titles(int32_t direction, uint32_t limit, List<String>* out);

  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return !text.empty() && text[0] == '/'; }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override { navigate(text); }
  bool on_key(const gui::KeyArgs& args) override;
  // Enables the menu items and buttons that apply right now and disables the others. Called whenever something they depend on changed, and before
  // a menu opens (MenuBar::on_opening).
  void update_commands();

 protected:
  void window_closed(gui::Window* window) override;

 private:
  enum class Request : uint8_t { None, Go, Back, Forward, Reload, Submit };
  struct Fetched;

  // What the page asks of the window.
  class Env final : public browser::IPageEnvironment {
   public:
    Env(WebBrowser& owner, allocators::IAllocator& allocator);
    bool fetch_text(StringView address, uint64_t limit, String* text) override;
    bool fetch_bytes(StringView address, uint64_t limit, ByteBuffer* out) override;
    bool fetch_element(const browser::ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) override;
    bool fetch_script(const browser::ElementFetch& request, String* text, bool* cors_same_origin) override;
    void prefetch(StringView address) override;
    UniquePointer<browser::IVideoClip> open_video(UniquePointer<ByteBuffer> data) override;
    UniquePointer<browser::IVideoClip> open_audio(UniquePointer<ByteBuffer> data) override;
    UniquePointer<media::IByteSource> open_source(StringView address) override;
    UniquePointer<browser::IVideoClip> open_video_source(UniquePointer<media::IByteSource> source) override;
    UniquePointer<browser::IVideoClip> open_audio_source(UniquePointer<media::IByteSource> source) override;
    bool video_decode_accelerated(StringView codec, uint32_t width, uint32_t height) override;
    void navigate(StringView address, bool replace) override;
    void navigate_post(StringView address, StringView content_type, StringView body) override;
    bool clipboard_get(String* text) override;
    void clipboard_set(StringView text) override;
    void clipboard_formats(String* csv) override;
    bool clipboard_read_format(StringView format, String* bytes) override;
    bool clipboard_write_items(const browser::ClipboardData& data) override;
    void pick_file(uint32_t node_serial, bool multiple) override;
    void set_hash(StringView hash) override;
    void reload() override;
    void history_go(int32_t delta) override;
    uint32_t history_length() override;
    void push_state(StringView address, StringView state_json, bool has_state, bool replace) override;
    bool history_entries(String* json, int64_t* index) override;
    void set_navigation_state(StringView json, bool has_state) override;
    void history_go_to_key(uint64_t key) override;
    bool open_window(StringView address, StringView target, bool noopener) override;
    bool open_window_post(StringView address, StringView target, StringView content_type, StringView body, bool noopener) override;
    void close_window() override;
    int notification_prompt(StringView origin) override { return owner_.notification_sink_ ? owner_.notification_sink_->prompt(origin) : 0; }
    uint32_t notification_show(StringView origin, StringView title, StringView body, bool sticky, StringView actions) override {
      return owner_.notification_sink_ ? owner_.notification_sink_->show(origin, title, body, sticky, actions) : 0;
    }
    void notification_close(uint32_t number) override {
      if (owner_.notification_sink_) owner_.notification_sink_->close(number);
    }
    void alert(StringView text) override;
    bool confirm(StringView) override { return false; }
    void scroll_to(int32_t x, int32_t y) override;
    bool fullscreen_supported() override { return !owner_.viewer(); }
    bool pip_supported() override { return true; }
    bool open_pip(uint32_t video_serial, uint32_t width, uint32_t height, browser::PageObjects& objects) override;
    void close_pip() override;
    bool set_fullscreen(bool on) override;
    uint64_t now_ms() override;
    uint64_t monotonic_us() override;
    void console(int, StringView) override {}
    browser::StorageHub& local_storage_hub() override;
    browser::StorageHub& session_storage_hub() override { return session_; }
    browser::PageHub& page_hub() override;
    browser::ServiceWorkerHub* service_workers() override { return owner_.sw_hub_; }
    browser::CacheStore* cache_store() override { return owner_.shared_caches_; }
    browser::IRtcService* rtc_service() override { return owner_.rtc(); }
    uint64_t tab_id() override { return tab_; }
    browser::CookieJar& cookies() override;
    bool http_request(const browser::FetchOptions& options, browser::NetResponse* response) override;
    void http_answered(const browser::NetResponse& response) override;
    UniquePointer<browser::IWebSocket> open_websocket(StringView url, StringView protocols, StringView origin, String* error) override;

   private:
    WebBrowser& owner_;
    browser::StorageHub session_;   // this tab's sessionStorage
    uint64_t tab_;
  };
  friend class Env;
  bool viewer() const { return viewer_.open != nullptr; }
  void viewer_changed() {
    if (viewer_.changed) viewer_.changed(viewer_.context);
  }

  static void on_back(void* self, gui::Control&);
  static void on_forward(void* self, gui::Control&);
  static void on_reload(void* self, gui::Control&);
  static void on_go(void* self, gui::Control&);
  static void on_open(void* self, gui::Control&);
  static void on_open_picked(void* self, gui::Control&);
  static void on_file_picked(void* self, gui::Control&);
  void ask_file(uint32_t node_serial);
  static void on_close(void* self, gui::Control&);
  static void on_load(void* self, gui::Control&);
  static void on_link(void* self, gui::Control&);
  static void on_hover(void* self, gui::Control&);
  static void on_node_click(void* self, gui::Control&);
  static void on_pointer(void* self, gui::Control&);
  static void on_mouse(void* self, gui::Control&);
  static void on_form_key(void* self, gui::Control&);
  static void on_view_resized(void* self, gui::Control&);
  static void on_timers(void* self, gui::Control&);
  static void on_caret(void* self, gui::Control&);
  void restart_caret();
  static void on_visibility(void* self, gui::Control&);
  static void on_window_gone(void* self, gui::Control&);
  void show_welcome();
  bool window_shown();
  static void on_stop(void* self, gui::Control&);
  static void on_new_tab(void* self, gui::Control&);
  static void on_open_location(void* self, gui::Control&);
  static void on_save(void* self, gui::Control&);
  static void on_save_picked(void* self, gui::Control&);
  static void on_cut(void* self, gui::Control&);
  static void on_copy(void* self, gui::Control&);
  static void on_paste(void* self, gui::Control&);
  static void on_delete(void* self, gui::Control&);
  static void on_select_all(void* self, gui::Control&);
  static void on_find(void* self, gui::Control&) { static_cast<WebBrowser*>(self)->show_find(); }
  static void on_find_next(void* self, gui::Control&) { static_cast<WebBrowser*>(self)->find_next(true); }
  static void on_find_previous(void* self, gui::Control&) { static_cast<WebBrowser*>(self)->find_next(false); }
  static void on_zoom_in(void* self, gui::Control&) { static_cast<WebBrowser*>(self)->zoom_step(true); }
  static void on_zoom_out(void* self, gui::Control&) { static_cast<WebBrowser*>(self)->zoom_step(false); }
  static void on_zoom_reset(void* self, gui::Control&) { static_cast<WebBrowser*>(self)->set_zoom(100); }
  static void on_copy_selection(void* self, gui::Control&) { (void)static_cast<WebBrowser*>(self)->page_.copy_selection(); }
  static void on_selection(void* self, gui::Control&) { static_cast<WebBrowser*>(self)->update_commands(); }
  static void on_help(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);
  static void on_menu_opening(void* self, gui::Control&);
  static void on_page_menu_opening(void* self, gui::Control&);
  static void on_open_link(void* self, gui::Control&);
  static void on_clear_answer(void* self, gui::Control&);
  // What the Edit menu's commands do: in the address box when it has the focus, else in the field of the page that is being typed in.
  enum class EditCommand : uint8_t { Cut, Copy, Paste, Delete, SelectAll };
  void edit(EditCommand command);
  void focus_address();
  void follow_link(StringView link);
  // The pages Back and Forward lead to, as items at the end of the Go menu (the page shown has the check mark).
  void rebuild_go_history();
  void set_loading(bool loading);
  // A message about `name` (%1 of `pattern`, see format_message) and `reason` (%2), as a notice.
  void notify_about(gui::NoticeKind kind, StringView pattern, StringView name, StringView reason = StringView());
  static void on_toggle_scripts(void* self, gui::Control&);
  static void on_toggle_dark(void* self, gui::Control&);
  static void on_toggle_third_party(void* self, gui::Control&);
  static void on_clear_site_data(void* self, gui::Control&);
  void apply_clear_site_data(const browser::NetResponse& response);
  void update_media();
  // Hides the window's own controls (menu, toolbar, status bar) and maximizes the window, or puts them back (the Fullscreen API).
  void apply_fullscreen(bool on);
  void settle();                       // after the page ran something: follow what it asked for, draw it again if it changed
  void refresh(bool keep_scroll);      // draws the loaded page again
  void present(UniquePointer<browser::PagePicture> picture, bool keep_scroll, uint32_t http_status);
  font::FontSet& layout_fonts();
  void schedule_timers();
  void apply_hash(StringView hash);
  uint64_t page_clock_ms();
  browser::MediaEnvironment current_media();
  bool post(Request kind, StringView target);
  void run_request();
  void load(Request kind, StringView target);
  bool post_form(StringView target, StringView content_type, StringView body);
  // `subresource`: a style sheet, script or picture that a page asked for (otherwise the page itself is being opened).
  bool fetch(StringView address, Fetched* page, uint64_t limit = kMaxFileBytes, bool subresource = false);
  bool fetch_post(StringView address, Fetched* page);
  void update_key_capture();
  bool fetch_file(StringView path, Fetched* page, uint64_t limit = kMaxFileBytes);
  // The answer for a script, style sheet or picture: from the downloads started ahead of time when they have it, else fetched now. False if it cannot be had.
  bool fetch_subresource(StringView address, uint64_t limit, ByteBuffer* body, bool* left_origin = nullptr);
  static bool prefetch_one(void* self, StringView address, ByteBuffer* body, bool* left_origin);   // (runs on a download thread)
  void show(Fetched& page);
  void remember(Request kind, StringView address);
  // Back / Forward to an entry of the document that is shown: nothing is loaded, the page gets a popstate.
  bool traverse_in_place(int32_t delta);
  void update_buttons();
  // Saves where the page is scrolled to (and its title) in the history entry it is on, as it is left.
  void leave_current();
  // The page asked to be asked before it is left: the question, and what happens with the answer.
  void ask_leave(Request kind, StringView target);
  static void on_leave_answer(void* self, gui::Control&);
  // The history entries the Back / Forward buttons list (right-click).
  static void on_history_opening(void* self, gui::Control&);
  static void on_history_hop(void* self, gui::Control&);
  void update_title(StringView page_title);
  void say(StringView text);
  void notify(gui::NoticeKind kind, StringView text) {
    if (!gui::NoticeDialog::post(notices_, manager(), kind, text)) say(text);
  }

  Viewer viewer_;

  struct Hop {
    WebBrowser* owner = nullptr;
    int32_t delta = 0;
  };
  static constexpr uint32_t kHops = 10;
  String rich_html_;                // the html a page put on the clipboard with its text (valid while the clipboard is still the one it wrote)
  uint64_t rich_sequence_ = 0;
  bool rich_valid_ = false;
  gui::MenuBar menu_;
  gui::ContextMenu back_menu_, forward_menu_, page_menu_;
  Hop hops_[2 * kHops];
  gui::MenuItem* hop_items_[2 * kHops] = {};
  // The Go menu's list: up to kGoBack pages back and kGoForward pages forward around the one shown.
  static constexpr uint32_t kGoBack = 6, kGoForward = 5, kGoEntries = kGoBack + 1 + kGoForward, kGoTextChars = 40;
  Hop go_hops_[kGoEntries];
  gui::MenuItem* go_items_[kGoEntries] = {};
  gui::MenuItem* go_separator_ = nullptr;
  gui::Menu* go_menu_ = nullptr;
  bool go_dirty_ = true;
  gui::MenuItem *new_tab_item_ = nullptr, *open_item_ = nullptr, *save_item_ = nullptr;
  gui::MenuItem *cut_item_ = nullptr, *copy_item_ = nullptr, *paste_item_ = nullptr, *delete_item_ = nullptr, *select_all_item_ = nullptr;
  gui::MenuItem *back_item_ = nullptr, *forward_item_ = nullptr, *reload_item_ = nullptr, *stop_item_ = nullptr;
  gui::MenuItem *link_item_ = nullptr, *page_back_item_ = nullptr, *page_forward_item_ = nullptr, *page_reload_item_ = nullptr, *page_save_item_ = nullptr;
  String menu_link_;                // the link the page's context menu was opened on ("" off a link)
  String shown_title_;              // the name of the page in the title bar
  ByteBuffer saved_;                // the page shown as it came (what Save Page As writes)
  String saved_headers_;            // the header lines of the response it came in
  bool saved_html_ = false;
  bool stop_requested_ = false;     // Stop was chosen while a page was being fetched (atomic)
  uint8_t page_capture_ = 0;        // the page's key capture mode as last set: kCaptureAll while a field of the page is typed in (atomic)
  gui::MessageDialog leave_dialog_, clear_dialog_;
  Request leave_kind_ = Request::None;
  String leave_target_;
  bool leave_confirmed_ = false;
  Optional<paint::ScrollOffset> restore_scroll_;     // where Back / Forward / Reload scrolls the page to once it is drawn
  String pending_referrer_, referrer_;
  bool replace_next_ = false;       // the next page replaces the history entry (a <meta refresh> without a delay)
  bool refresh_armed_ = false, refresh_replace_ = false;
  uint64_t refresh_due_ms_ = 0;
  String refresh_target_;
  List<String> defer_opens_;        // window.open() addresses to hand to the desktop
  String window_name_;
  List<String> defer_open_targets_;
  List<String> defer_open_types_, defer_open_bodies_;   // (for each: the content type and body when a form was posted into the new window)
  bool want_close_ = false, opened_by_script_ = false;
  // WebRTC: the peer connections of this window's pages, made when the first page asks and the network can do UDP.
  browser::IRtcService* rtc();
  class RtcRandom final : public crypto::IRandom {
   public:
    bool fill(ByteView out) override;
  };
  RtcRandom rtc_random_;
  rtc::IRtcAudioDevices* rtc_audio_ = nullptr;
  UniquePointer<rtc::RtcService> rtc_service_;
  INotificationSink* notification_sink_ = nullptr;
  OpenWindowFn open_fn_ = nullptr;
  void* open_ctx_ = nullptr;
  BrowserToolbar toolbar_;
  gui::Panel status_bar_;
  gui::Button back_, forward_, reload_, stop_, go_;
  gui::Label address_label_;
  AddressBox address_;
  gui::Label status_;
  gui::PageView page_;
  PageFindBar find_bar_;
  gui::MenuItem *find_item_ = nullptr, *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr, *zoom_reset_item_ = nullptr, *page_copy_item_ = nullptr;
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  browser::IPageLoader* loader_ = nullptr;
  browser::CookieJar* shared_jar_ = nullptr;
  browser::StorageHub* shared_local_ = nullptr;
  browser::PageHub* shared_hub_ = nullptr;
  browser::ServiceWorkerHub* sw_hub_ = nullptr;
  browser::CacheStore* shared_caches_ = nullptr;
  browser::StorageHub own_local_;
  browser::PageHub own_hub_;
  int32_t request_delta_ = 0;       // how far Back / Forward goes in the history
  UniquePointer<font::FontSet> layout_fonts_;   // the fonts the page is measured with (on the handler thread; the view paints with a set of its own)
  // The origin of the page being shown, which everything the page view fetches for it is asked for in the name of (NetRequest::initiator). Download threads read it.
  void set_initiator(StringView address);
  [[nodiscard]] bool copy_initiator(String* out);
  kernel::Mutex initiator_lock_;
  String initiator_;
  uint32_t document_ = 0;           // the number of the document shown (it changes whenever a page is loaded)
  gui::Handler load_handler_;
  // The page's work (loading, scripts, timers, clicks and keys on it) runs on a thread of the browser's own, not on the window's handler thread that the whole
  // desktop shares. The page controls fire immediate handlers that only queue the real ones here.
  void queue(const gui::Handler& handler, gui::Control& sender, bool coalesce) { worker_.post(handler, sender, coalesce); }
  static void route_node(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->node_handler_, s, false); }
  static void route_pointer(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->pointer_handler_, s, true); }
  static void route_mouse(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->mouse_handler_, s, true); }
  static void route_pip(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->pip_handler_, s, true); }
  static void on_pip_changed(void* self, gui::Control&);
  static void route_resize(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->resize_handler_, s, true); }
  static void route_scroll(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->scroll_handler_, s, true); }
  static void on_view_scrolled(void* self, gui::Control&);
  static void route_area_scroll(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->area_handler_, s, true); }
  static void on_area_scrolled(void* self, gui::Control&);
  static void route_key(void* self, gui::Control& s) { auto* b = static_cast<WebBrowser*>(self); b->queue(b->key_handler_, s, false); }
  UnixClock unix_clock_ = nullptr;
  void* unix_clock_context_ = nullptr;
  audio::AudioMixer* mixer_ = nullptr;
  hardware::SystemVideoCodecs* codecs_ = nullptr;
  const hardware::IClock* clock_ = nullptr;
  bool canvas_accelerated_ = false;
  bool scripts_enabled_ = true, dark_ = false;
  gui::MenuItem *scripts_item_ = nullptr, *dark_item_ = nullptr, *third_party_item_ = nullptr;
  bool block_third_party_ = false;
  gui::Handler pointer_handler_, mouse_handler_, node_handler_, resize_handler_, scroll_handler_, area_handler_, timer_handler_, key_handler_, caret_handler_;
  // The blinking caret of a focused text field: tick() flips the phase every half period (counted from the last key or click, so it stays
  // solid while typing) and queues caret_handler_, which tells the page. `caret_blinks_` is kept by the handler thread.
  static constexpr uint64_t kCaretHalfPeriodMs = 530;
  bool caret_blinks_ = false;
  uint8_t caret_phase_ = 0;      // 1 = hidden half
  uint64_t caret_epoch_ms_ = 0;
  Env env_;
  UniquePointer<browser::Page> live_;
  browser::MediaEnvironment media_;
  // what the page asked for while it ran, done when it has returned
  bool defer_reload_ = false;
  int32_t defer_history_ = 0;
  Optional<paint::ScrollOffset> defer_scroll_;
  String defer_go_;
  bool want_go_ = false, want_post_ = false;
  PictureInPictureWindow pip_window_;   // (the window of a video in Picture-in-Picture)
  gui::Handler pip_handler_;
  uint32_t pip_w_ = 0, pip_h_ = 0;      // the size of its picture the page was told
  int8_t defer_fullscreen_ = 0;      // 1 enter, 2 leave (the page asked), 3 leave (the window did: Escape, another page)
  bool fullscreen_ = false;
  uint32_t pending_file_node_ = 0;   // the file input a picked file is for
  String defer_type_, defer_body_, request_type_, request_body_;
  uint64_t uptime_ms_ = 0, clock_base_unix_ = 0, clock_base_up_ = 0, next_due_ms_ = 0;
  bool clock_based_ = false, timer_pending_ = false;
  // A busy page is drawn again at most every kMinRefreshGapMs, and after a drawing that took long only once its scripts had twice that time (at most
  // kMaxRefreshWaitMs: see RefreshPacing.hpp); a page that is not shown runs its timers once a second and is not drawn at all.
  static constexpr uint64_t kMinRefreshGapMs = 100, kMaxRefreshWaitMs = 1000, kHiddenTimerGapMs = 1000;
  uint64_t next_refresh_ms_ = 0;   // when a page that timers keep changing may be drawn again (written by the handler thread, read by tick: atomic)
  uint64_t last_hidden_run_ms_ = 0;
  bool in_timers_ = false;          // (settle() runs for a timer: handler thread only)
  bool refresh_deferred_ = false;   // (written by tick and the handler thread alike: atomic)
  bool page_shown_ = true;   // Page Visibility: is the tab selected in a window that is not minimized (written by tick, read on the handler thread)
  gui::Handler visibility_handler_;
  gui::Handler gone_handler_;   // (the window was closed: the page goes, and its sounds with it)
  uint32_t reported_errors_ = 0;
  uint32_t script_errors_ = 0;
  String script_log_;
  String load_timing_;   // where the time of the last page load went (Page::timing_summary)
  browser::SessionHistory history_;
  browser::CookieJar own_jar_;   // (the cookies, when the window is not given a jar to share)
  String current_, request_target_, status_text_;
  Request request_ = Request::None;
  bool loading_ = false;
  HandlerThread worker_;                     // (before the prefetcher: stopped after it)
  browser::ResourcePrefetcher prefetcher_;   // (last: its threads end before anything they use is destroyed)
};

}  // namespace desktop
