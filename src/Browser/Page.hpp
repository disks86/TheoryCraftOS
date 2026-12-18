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

// A web page that has been loaded: its document tree, its style sheets, its scripts (an Engine with the DOM installed), and everything that happens to it
// after the first drawing - clicks, timers, a window of another size, a changed colour scheme. The browser window creates a Page for each HTML page it
// shows, asks it to draw itself into an HtmlDocument whenever changed() says the tree or the display changed, and tells it what the user does. Pages
// reach the outside through an IPageEnvironment. All of it is used from one thread (the browser's handler thread).
//
//   Page page(allocator, environment, "http://example.com/", media_environment, /*scripts*/ true);
//   page.load(html);                    // reads the tree, runs the scripts, fires DOMContentLoaded and load
//   page.render(&document);             // fetches the style sheets it links to, and fills `document` with what the page looks like
//   page.click(serial, x, y);           // a click on the node a run came from (see Run::node)
//   if (page.changed()) page.render(&document);
#pragma once
#include "Browser/CookieJar.hpp"
#include "Browser/ColorPanel.hpp"
#include "Browser/DatePicker.hpp"
#include "Browser/DomBindings.hpp"
#include "Browser/IRtcService.hpp"
#include "Browser/HtmlDocument.hpp"
#include "Browser/PageFonts.hpp"
#include "Browser/PageHub.hpp"
#include "Browser/PagePicture.hpp"
#include "Browser/Media.hpp"
#include "Browser/FramePainter.hpp"
#include "Browser/Objects.hpp"
#include "Browser/Renderer.hpp"
#include "Dom/Dom.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Paint/ControlText.hpp"
#include "Paint/HitTest.hpp"
#include "Paint/PaintBuilder.hpp"
#include "Font/FontSet.hpp"
#include "Script/Engine.hpp"
#include "Utility/UniquePointer.hpp"

namespace layout {
class FontMeasurer;
}

namespace browser {

// What a page asks of the browser it is shown in.
class PageObjectEnv;

class IPageEnvironment : public IObjectEnvironment {
 public:
  // The service workers of the browser and the caches of the Cache API, shared by all its pages (nullptr: the browser has none; a page then keeps caches of its own).
  virtual ServiceWorkerHub* service_workers() { return nullptr; }
  virtual CacheStore* cache_store() { return nullptr; }
  // WebRTC (nullptr: the browser has none).
  virtual IRtcService* rtc_service() { return nullptr; }
  // The text at an address (a script or a style sheet), at most `limit` bytes. False if it cannot be had.
  virtual bool fetch_text(StringView address, uint64_t limit, String* text) = 0;
  // An element's resource for the page at request.page_address (see IObjectEnvironment::fetch_element). The default makes a CORS request (crossorigin) with
  // http_request(), which checks the answer; without crossorigin it asks fetch_bytes(), which cannot say where the answer came from, so it is not
  // CORS-same-origin. A browser that can tell (WebBrowser: the downloads remember their redirects) overrides it.
  bool fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) override;
  // A classic script without crossorigin (request.cors is None): its text, and whether it is CORS-same-origin for the page at request.page_address. A script
  // that is not runs with its errors muted (window.onerror is told "Script error." and nothing of where). The default reads fetch_text() and goes by the
  // address: an environment without a network of its own (local files, tests) does not redirect to another origin. A browser that can tell overrides it.
  virtual bool fetch_script(const ElementFetch& request, String* text, bool* cors_same_origin);
  // The page is going to ask for `address` (a script, style sheet or picture) soon: start getting it, without waiting. Optional; what it does not do the later
  // fetch_text() / fetch_bytes() does.
  virtual void prefetch(StringView address) { (void)address; }
  virtual void navigate(StringView address, bool replace) = 0;
  virtual void set_hash(StringView hash) = 0;
  virtual void reload() = 0;
  virtual void history_go(int32_t delta) = 0;
  virtual uint32_t history_length() = 0;
  // history.pushState() / replaceState() from the page (the browser adds or changes the history entry), and the state of the entry the page is on (JSON text).
  virtual void push_state(StringView address, StringView state_json, bool has_state, bool replace) = 0;
  virtual bool history_state(String* json) { (void)json; return false; }
  // The session history for the Navigation API: a JSON array of {"key","id","url","state"} for the entries of the tab, and the index of the current one. False if
  // the browser has none. The navigation state of the current entry is kept apart from history.state; traverseTo() names an entry by its key.
  virtual bool history_entries(String* json, int64_t* index) { (void)json; (void)index; return false; }
  virtual void set_navigation_state(StringView json, bool has_state) { (void)json; (void)has_state; }
  virtual void history_go_to_key(uint64_t key) { (void)key; }
  // window.open(): a new window (tab) for `address`; `target` is the name it was given ("" or _blank: always a new one). False if the browser cannot or will not (a
  // pop-up blocker). close_window() is window.close() of a page that was opened by a script.
  virtual bool open_window(StringView address, StringView target, bool noopener) { (void)address; (void)target; (void)noopener; return false; }
  // The same for a form that is posted: the new window shows the answer to the request. False if the browser cannot.
  virtual bool open_window_post(StringView address, StringView target, StringView content_type, StringView body, bool noopener) { (void)address; (void)target; (void)content_type; (void)body; (void)noopener; return false; }
  virtual void close_window() {}
  virtual void alert(StringView text) = 0;
  virtual bool confirm(StringView text) = 0;
  virtual void scroll_to(int32_t x, int32_t y) = 0;   // the page asked for a position, in CSS pixels
  // The Fullscreen API: can the window go fullscreen, and make it so (true) or put it back (false). Returns whether the window did. The window may also leave
  // fullscreen by itself (Escape, another page): Page::fullscreen_left() then says so.
  virtual bool fullscreen_supported() { return false; }
  virtual bool set_fullscreen(bool on) { (void)on; return false; }
  // Picture-in-Picture: can the browser show a video in a window of its own; open that window for the video with this serial (objects.paint_pip() draws it), `width` x
  // `height` pixels; close it. When the user closes it or resizes it, Page::pip_left() / pip_resized() say so.
  virtual bool pip_supported() { return false; }
  virtual bool open_pip(uint32_t video_serial, uint32_t width, uint32_t height, PageObjects& objects) { (void)video_serial; (void)width; (void)height; (void)objects; return false; }
  virtual void close_pip() {}
  // Notifications and Push (the service worker hub keeps the permissions, the notifications and the push subscriptions; the browser shows them to the user).
  // Asks the user whether `origin` may show notifications: 1 allowed, 0 blocked, -1 not answered yet (the browser then calls ServiceWorkerHub::set_notification_permission()
  // when the user has answered). Without a user to ask, a page is blocked.
  virtual int notification_prompt(StringView origin) { (void)origin; return 0; }
  // Shows a notice to the user (`sticky`: until the user deals with it; `actions`: the texts of its buttons, one on each line, at most two). Returns its number (0: it cannot be shown). When the user clicks it or sends it away the browser calls
  // ServiceWorkerHub::notification_activated() (with the button, if one was) / notification_closed() with that number.
  virtual uint32_t notification_show(StringView origin, StringView title, StringView body, bool sticky, StringView actions) {
    (void)origin; (void)title; (void)body; (void)sticky; (void)actions;
    return 0;
  }
  virtual void notification_close(uint32_t number) { (void)number; }
  virtual uint64_t now_ms() = 0;                 // milliseconds since 1970 (0 without a clock)
  virtual uint64_t monotonic_us() { return 0; }  // microseconds since some fixed moment, for timing the phases of a page load (0 without a clock)
  virtual void console(int level, StringView text) = 0;
  // Web Storage: the hub of localStorage (all origins, all windows) and the one of this tab's sessionStorage; and what the pages share to talk to each other.
  virtual StorageHub& local_storage_hub() = 0;
  virtual StorageHub& session_storage_hub() = 0;
  virtual PageHub& page_hub() = 0;
  virtual uint64_t tab_id() { return 1; }   // (tells the pages of one tab from those of another: they share a sessionStorage)
  // The cookies of the browser (shared by all its pages), and the network for fetch() and XMLHttpRequest.
  virtual CookieJar& cookies() = 0;
  // May be called on worker threads, several at a time.
  virtual bool http_request(const FetchOptions& options, NetResponse* response) {
    (void)options;
    response->error.assign("This browser cannot make requests.");
    return false;
  }
  // The answer to http_request() reaches the script (on the thread that runs the page).
  virtual void http_answered(const NetResponse& response) { (void)response; }
  // A WebSocket for a page (see IPageLoader::open_websocket).
  virtual UniquePointer<IWebSocket> open_websocket(StringView url, StringView protocols, StringView origin, String* error) {
    (void)url;
    (void)protocols;
    (void)origin;
    error->assign("This browser cannot open WebSockets.");
    return UniquePointer<IWebSocket>();
  }
  // A form was submitted with method=post: the page at `address` is the answer to `body` (of that content type). Without this, the browser has no way to
  // post, and the form is sent as a GET.
  virtual void navigate_post(StringView address, StringView content_type, StringView body) { (void)content_type; (void)body; navigate(address, false); }
  // The clipboard, for Ctrl+C / X / V in a text field. (False / nothing without one.)
  virtual bool clipboard_get(String* text) { (void)text; return false; }
  virtual void clipboard_set(StringView text) { (void)text; }
  // The same for more than text (see IDomHost). The defaults know only text.
  virtual void clipboard_formats(String* csv) {
    String text(csv->allocator());
    csv->clear();
    if (clipboard_get(&text) && !text.empty()) csv->assign("text/plain");
  }
  virtual bool clipboard_read_format(StringView format, String* bytes) { return format.equals("text/plain") && clipboard_get(bytes); }
  virtual bool clipboard_write_items(const ClipboardData& data) {
    if (!data.has_text) return false;
    clipboard_set(data.text);
    return true;
  }
  // The user clicked a file input (the node with that serial): let them choose; Page::file_chosen() is called for each file they pick. (Nothing without a file dialog.)
  virtual void pick_file(uint32_t node_serial, bool multiple) { (void)node_serial; (void)multiple; }
  // (IObjectEnvironment: fetch_bytes() for pictures and videos, open_video(); pages without pictures need neither)
  bool fetch_bytes(StringView, uint64_t, ByteBuffer*) override { return false; }

 protected:
  IPageEnvironment() = default;
  ~IPageEnvironment() = default;
};

class Page final : public script::IHost, public IDomHost, public dom::IScriptRunner, public IStyleSource, public IFrameSource, public IContainerSizes, private ISvgStyles, private ICanvasFonts, private paint::IFramePictures, private paint::IGroupEffects, private IShapeFinder {
 public:
  static constexpr uint32_t kMaxExternalScripts = 96, kMaxStyleSheets = 32;
  static constexpr uint64_t kMaxScriptBytes = 16u << 20, kMaxStyleSheetBytes = 8u << 20;   // (a big site's script bundle is 10 MB, its style sheet 4: what a fetch may return is capped at 16 MiB by the loader)

  Page(allocators::IAllocator& allocator, IPageEnvironment& environment, StringView address, const MediaEnvironment& media, bool scripts);
  ~Page();
  Page(const Page&) = delete;
  Page& operator=(const Page&) = delete;

  // Reads the page: the tree, the scripts (when enabled), then readyState "interactive", DOMContentLoaded, "complete" and load. False if memory ran out.
  bool load(StringView html);
  // The name of the encoding the page's bytes were read in (document.characterSet); call before load().
  void set_character_set(dom::Encoding e) {
    doc_.character_set.assign(dom::encoding_display_name(e));
    doc_.character_encoding = static_cast<uint8_t>(e);
  }
  // Fetches the style sheets the page links to that have not been fetched, and draws the page into `out`.
  bool render(HtmlDocument* out);
  // The same as render(), as pixels: lays the page out for the display's width in CSS pixels (media().width) with `fonts` and builds what is painted into `out`.
  // `fonts` is for this thread's measuring: the painter uses a font set of its own.
  bool render_picture(PagePicture* out, font::FontSet& fonts);
  // The fonts script geometry (offsetWidth, getBoundingClientRect, ...) is measured with. With them, reading the size of an element after the page changed lays
  // the page out again first, as a browser does; without them (or before the first picture) a script sees the sizes of the last picture. Must outlive the page.
  void set_layout_fonts(font::FontSet* fonts) {
    layout_fonts_ = fonts;
    objects_.set_lazy_images(scripts_enabled_ && fonts != nullptr);
  }
  // Has the tree changed, or the display (set_media()), since the last render()?
  bool changed();
  // True while frames or pictures with loading="lazy" have come near the window and are to be loaded when the page is drawn next.
  bool lazy_due();
  // How often the boxes of this page were laid out for a picture (a picture that only shows something new in its frames needs no layout).
  uint64_t layouts() const { return layouts_; }
  // Did something visible change that is not in the tree (a canvas drawn on, a video frame)? Then the view only needs painting again.
  bool take_visual_change();
  // What changed on screen without the page changing: see PageObjects::take_changes (the serials of the elements whose picture alone changed). Frames count too.
  uint32_t take_visual_changes(ArrayView<uint32_t> nodes);
  // Draws the objects of its pictures, those of the pages in its frames too (objects() has only its own).
  IObjectPainter& object_painter() { return painter_; }

  // The display changed (the window was resized, the colour scheme was switched): the page's numbers and its matchMedia() lists follow, and `resize`
  // fires. A style sheet's @media rules are read again by the next render().
  void set_media(const MediaEnvironment& media);
  // A click on a node (Run::node): the click event goes to it and up; if nothing stops it, a link is followed. Without scripts only the link is. When the
  // node is a picture, video or canvas, `object` is its ObjectKind and (lx, ly) where in its w x h rectangle the click was: a video with controls plays or
  // pauses.
  void click(uint32_t node_serial, int32_t x, int32_t y, uint8_t object = 0, int32_t lx = 0, int32_t ly = 0, uint32_t w = 0, uint32_t h = 0);
  // The pointer is over the node with that serial (0: over none), pressed or not: the node and its ancestors take :hover (and :active), and the page is drawn again
  // if a style rule depends on that.
  void set_pointer(uint32_t node_serial, bool pressed);
  // What the mouse did over the page, for its scripts: pointerdown / mousedown and their friends, with over, out, enter and leave when the pointer comes to
  // another element, and pointer capture. (x, y) is a place in the page in CSS pixels, `button` the DOM's number of the one that changed (0 left, 1 middle,
  // 2 right), `buttons` the DOM's bits of those still held. False: the page did not want what a press does (preventDefault() of mousedown): no text is
  // selected and the focus stays where it is. The click itself is click(), told after the Up.
  struct PointerInput {
    enum class Kind : uint8_t { Move, Down, Up, Leave, Wheel };      // (Leave: the pointer went off the page)
    Kind kind = Kind::Move;
    uint8_t button = 0, buttons = 0;
    bool ctrl = false, shift = false, alt = false;
    uint8_t clicks = 1;      // a Down or Up: the how manieth press in a row it is
    uint32_t node = 0;       // the serial of the node under the pointer (0: the page itself)
    int32_t x = 0, y = 0;
    int32_t wheel_x = 0, wheel_y = 0;   // a Wheel: how far it wants to scroll, in CSS pixels (down and right are positive)
    bool waits = false;      // ... and whether the scrolling waits for what pointer() answers (else a listener cannot prevent it)
  };
  bool pointer(const PointerInput& input);
  // Moves pictures and videos along (animated pictures, playing videos) and fires the events that follow (load, error, timeupdate, ended ...); true if
  // anything visible changed or an event was fired. Called often while objects().animating().
  bool step_objects(double now_ms);
  PageObjects& objects() override { return objects_; }

  // A file the user picked for the file input with that node serial (which says which frame it is in): its name, type and bytes.
  void file_chosen(uint32_t node_serial, StringView name, StringView type, ConstByteView bytes);

  // --- History
  // The state (JSON text) that the history entry this page was opened at carries: set before load(), when the browser goes back or forward to a page that was
  // left with pushState().
  void set_history_state(StringView json, bool has_state);
  // The browser went to another entry of this same document (Back / Forward between pushState() entries, or fragment changes): the address and state are those of that
  // entry, and `popstate` (and `hashchange`, if only the fragment differs) fire.
  void traverse(StringView address, StringView state_json, bool has_state);

  // --- Frames
  Page* root() { return parent_ ? parent_->root() : worker_owner_ ? worker_owner_->root() : this; }   // (a worker is in the tree of the page that owns it: its message ports are numbered and routed there)
  // This page is the content of the <iframe> with that node serial in `parent` (set before load()). How deep and how many: kMaxFrameDepth, kMaxFrames.
  void set_parent(Page* parent, uint32_t frame_serial, uint32_t depth) {
    parent_ = parent;
    frame_serial_ = frame_serial;
    depth_ = depth;
    window_id_ = parent->frame_window_id(frame_serial);
  }
  // How much a script may run in one task (instructions) and hold (bytes of heap) before it is stopped; the defaults are for pages on the web. Before load().
  void set_script_limits(uint64_t instructions, uint64_t memory_bytes) {
    instruction_limit_ = instructions;
    memory_limit_ = memory_bytes;
  }
  void blur() { set_focus(nullptr); }
  // --- IFrameSource
  const HtmlDocument* frame_document(const dom::Node* iframe, uint32_t* tag) override;

  // --- Forms
  // The keys a form control understands. `modifiers`: 1 shift, 2 control, 4 alt.
  enum class FormKey : uint8_t { Character, Enter, Backspace, Delete, Tab, Escape, Left, Right, Up, Down, Home, End, PageUp, PageDown, F4 };
  // A key pressed while the page has the focus. True if a control took it (typing, Tab, Enter ...); false if the view should do what it does with it
  // (scroll). With nothing focused only Tab is taken (it focuses the first control).
  bool key(FormKey key, char character, uint8_t modifiers);
  // Is a control focused (a key goes to it)? Does the page have any control to step to?
  bool has_focus() const;
  // Does the focused control (here or in a frame) show a caret, so that a blink asks for a new picture of the page?
  bool caret_blinks() const;
  // The blink phase of the caret of the focused field. The next changed()/render() reflect it.
  void set_caret_visible(bool visible);
  bool has_controls();
  // Does the page, or one in a frame of it, listen for keys although nothing has the focus (a game, a player)?
  bool hears_keys();
  // Must the wheel wait for what a listener of the page says before it scrolls, is the page only to be told, or does it not listen at all? (Frames count too.)
  WheelInterest wheel_interest();
  // Is a modal <dialog> open (the rest of the page does not take clicks or keys)?
  bool has_modal() { return modal_dialog() != nullptr; }
  // Runs the timers that are due at `now_ms` (the host clock); true if any ran.
  bool run_due_timers(double now_ms);
  // When the next timer is due (host clock); false if none is waiting.
  bool next_timer(double* due_ms);
  // Where the page asked to be scrolled to (a script called scrollTo, or the address has a fragment), in CSS pixels. False if it did not since the last call.
  bool take_scroll_request(paint::ScrollOffset* to);
  // The address of the page that led here (document.referrer); set before load().
  void set_referrer(StringView referrer) { referrer_.assign(referrer); }
  // Leaving the page: fires `beforeunload`; true if a listener asked for a confirmation (preventDefault() or a returnValue).
  bool before_unload();
  // The page is going away: `visibilitychange` (hidden), `pagehide`, `unload`.
  void unload();
  // The page was scrolled (by the user or a script): window.scrollX and scrollY follow, `scroll` fires and intersection observers look again. In CSS pixels.
  void set_scroll(paint::ScrollOffset to);
  // The user scrolled a box on the page (PagePicture::scroll_areas) to (x, y), in CSS pixels.
  void scroll_area_to(uint32_t node, int32_t x, int32_t y);
  // The page is shown to the user (true) or not - its tab is in the background, its window minimized: document.hidden / visibilityState follow, `visibilitychange` fires
  // when that changes, and requestAnimationFrame callbacks wait while it is hidden. Frames of the page follow. May be called before load().
  void set_visible(bool visible);
  bool visible() const { return !hidden_; }
  // Has the page set history.scrollRestoration to "manual"?
  bool scroll_restoration_manual();
  // The fragment of the page's address is scrolled to when the page is next drawn (after load, and a fragment change).
  void scroll_to_fragment() { fragment_pending_ = true; }
  // A <meta http-equiv=refresh> in the page: the delay in seconds and the address ("" = reload); false if there is none.
  bool meta_refresh(double* seconds, String* address);

  dom::Document& document() { return doc_; }
  StringView address() override { return address_.view(); }
  // What the addresses in the page are relative to: the href of its first <base> that has one, or else the page's own address (or that of the page around a srcdoc frame).
  StringView base_address() override;
  void set_address(StringView address) { address_.assign(address); }
  // The title: what <title> says now.
  StringView page_title();
  bool scripting() const { return scripts_enabled_; }
  // What scripts printed (one line each, errors included), how many errors they had and the first of them.
  StringView log() const { return log_.view(); }
  uint32_t errors() const { return errors_; }
  // Where the time of the load went: the downloads, the scripts, the style/layout/paint passes (empty without a monotonic clock).
  void timing_summary(String* out) const;
  StringView first_error() const { return first_error_.view(); }

  // --- script::IHost
  void console(int level, StringView text) override;
  void alert(StringView text) override { env_.alert(text); }
  void document_write(StringView text, bool newline) override;
  bool ignores_writes() const override { return running_deferred_; }
  uint64_t now_ms() override { return env_.now_ms(); }
  StringView location() override { return address_.view(); }
  StringView title() override { return page_title(); }
  void set_title(StringView title) override;
  StringView user_agent() override { return "Mozilla/5.0 (compatible; TheoryCraftOS-Browser/1.0)"; }
  // (an error of a timer or a listener the engine called: the window hears of it as that task ends)
  bool report_uncaught(StringView text) override {
    script_error(text);
    return true;
  }

  // --- IDomHost
  const MediaEnvironment& media() override { return media_; }
  void navigate(StringView address, bool replace) override { env_.navigate(address, replace); }
  void set_hash(StringView hash) override;
  void reload() override { env_.reload(); }
  void history_go(int32_t delta) override { env_.history_go(delta); }
  uint32_t history_length() override { return env_.history_length(); }
  void push_state(StringView address, StringView state_json, bool has_state, bool replace) override;
  bool history_state(String* json) override;
  bool history_entries(String* json, int64_t* index) override { return env_.history_entries(json, index); }
  void set_navigation_state(StringView json, bool has_state) override { env_.set_navigation_state(json, has_state); }
  void history_go_to_key(uint64_t key) override { env_.history_go_to_key(key); }
  bool open_window(StringView address, StringView target, bool noopener) override { return env_.open_window(address, target, noopener); }
  void navigate_target(StringView address, StringView target, bool noopener) override {
    if (!send_to_target(target, address, nullptr, StringView(), noopener)) env_.navigate(address, false);
  }
  void close_window() override { env_.close_window(); }
  StringView referrer() override { return referrer_.view(); }
  void scroll_node_into_view(dom::Node* node) override;
  bool scroll_box(dom::Node* node, ScrollBox* out) override;
  void scroll_box_to(dom::Node* node, int32_t x, int32_t y) override;
  bool node_rect(dom::Node* node, double* rect8) override;
  bool node_boxes(dom::Node* node, List<NodeBox>* out) override;
  bool node_bounds(dom::Node* node, NodeBox* out) override;
  int node_clips(dom::Node* node) override;
  bool elements_at_point(double x, double y, List<dom::Node*>* out) override;
  bool text_boxes(dom::Node* text, uint32_t from, uint32_t to, List<NodeBox>* out) override;
  bool text_at_point(double x, double y, dom::Node** text, uint32_t* at) override;
  bool control_at_point(double x, double y, ControlPlace* out) override;
  bool fetch_classic_script(StringView address, String* text, bool* cors_same_origin) override { return fetch_script_text(address, text, cors_same_origin); }
  bool layout_ready() override { return pictured_; }
  bool confirm(StringView text) override { return env_.confirm(text); }
  void scroll_to(int32_t x, int32_t y) override;
  bool page_extent(int32_t* width, int32_t* height, int32_t* left) override;
  bool pip_supported() override { return env_.pip_supported(); }
  dom::Node* pip_element() override;
  int pip_request(dom::Node* video, uint32_t* width, uint32_t* height) override;
  void pip_exit() override;
  bool clipboard_read(String* text) override { return env_.clipboard_get(text); }
  void clipboard_write(StringView text) override { env_.clipboard_set(text); }
  void clipboard_formats(String* csv) override { env_.clipboard_formats(csv); }
  bool clipboard_read_format(StringView format, String* bytes) override { return env_.clipboard_read_format(format, bytes); }
  bool clipboard_write_items(const ClipboardData& data) override { return env_.clipboard_write_items(data); }
  bool fullscreen_supported() override { return env_.fullscreen_supported(); }
  dom::Node* fullscreen_element() override;
  bool fullscreen_request(dom::Node* element) override;
  void fullscreen_exit() override;
  bool computed_style(const dom::Node* element, Style* out) override;
  bool computed_pseudo_style(const dom::Node* element, PseudoElement pseudo, Style* out) override;
  bool container_size(const dom::Node* element, StringView name, int32_t* width_px, int32_t* height_px) override;   // for @container rules
  const StyleSheet* computed_style_sheet() override { return &style_sheet(); }
  bool video_decode_accelerated(StringView codec, uint32_t width, uint32_t height) override { return env_.video_decode_accelerated(codec, width, height); }
  dom::Document* parse_document(StringView html) override;
  StorageArea& local_storage() override { return env_.local_storage_hub().area(storage_origin()); }
  StorageArea& session_storage() override { return env_.session_storage_hub().area(storage_origin()); }
  void storage_changed(bool session, const String* key, const String* old_value, const String* new_value) override;
  void cookie_get(String* out) override;
  void cookie_set(StringView text) override;
  void cookie_details(StringView url, String* out) override;
  bool cookie_write(StringView text) override;
  bool http_request(const FetchOptions& options, NetResponse* response) override;
  void http_answered(const NetResponse& response) override { env_.http_answered(response); }
  void page_origin(String* out) override;
  uint32_t ws_open(StringView url, StringView protocols, String* error) override;
  int ws_state(uint32_t id) override;
  bool ws_send(uint32_t id, bool text, ConstByteView data) override;
  void ws_close(uint32_t id, uint16_t code, StringView reason) override;
  bool ws_receive(uint32_t id, bool* text, ByteBuffer* data) override;
  void ws_info(uint32_t id, String* protocol, uint16_t* code, String* reason, bool* opened) override;
  bool rtc_available() override { return env_.rtc_service() != nullptr; }
  uint32_t rtc_create(StringView ice_servers, String* error) override;
  bool rtc_op(uint32_t id, StringView name, StringView a, StringView b, ConstByteView bytes, int64_t n1, int64_t n2, String* out) override;
  void rtc_release(uint32_t id) override;
  void ws_release(uint32_t id) override;
  uint32_t worker_start(StringView source, StringView url, StringView name, bool module, String* error) override;
  void worker_post(uint32_t id, StringView message, StringView ports) override;
  void worker_terminate(uint32_t id) override;
  void worker_pump() override;
  bool worker_next_event(uint32_t* id, uint32_t* kind, String* text, String* ports) override;
  bool worker_scope() override { return worker_runtime_ != nullptr; }
  StringView worker_scope_name() override;
  void worker_scope_post(StringView message, StringView ports) override;
  void worker_scope_fail(StringView text, bool unusable, StringView filename) override;
  void worker_scope_close() override;
  bool worker_scope_blob(StringView address, String* wire) override;
  bool compile_handler(StringView code, script::Value* function) override;
  bool compile_function(StringView source, script::Value* function) override;
  ServiceWorkerHub* service_workers() override { return sw_hub_ ? sw_hub_ : env_.service_workers(); }
  uint32_t service_worker_client() override { return sw_client_; }
  uint32_t service_worker_id() override { return sw_worker_; }
  CacheStore& cache_store() override;

  // --- Service workers
  IPageEnvironment& environment() { return env_; }
  // This page is the global scope of that worker of `hub`, not a document (set before the first script runs).
  void set_service_worker(ServiceWorkerHub* hub, uint32_t worker);
  // Runs the worker's script in the global scope (the engine is started if needed). False with *error if it threw or does not compile.
  bool run_worker_script(StringView source, String* error);
  // Calls a global function of the built-in scripts (see DomBindings::call_hook); microtasks the call queued have run when it returns.
  bool call_global(StringView name, const DomBindings::HookArg* args, uint32_t count, String* result = nullptr);
  // The names the host keeps out of the page's reach (script::Vm::internals()), each followed by a newline; empty before the engine has started. For
  // tests that check that none of them can be reached from the page.
  void internal_names(String* out);
  // The names of the hidden keys the library has used so far (Vm::hidden_key), one per line: for tests that check no page can reach them.
  void hidden_key_names(String* out);
  // For tests: gives the page's global object hiddenOf(v), true when `v` is one of those hidden keys - which no value a page's script holds may ever be.
  // Call before the engine starts (before load()).
  void add_hidden_probe() { hidden_probe_ = true; }
  // Runs the timers that are waiting without waiting for them to be due (at most `max`; up to the last setTimeout, intervals alone are not run ahead); true if
  // any could run. has_timers(): is one waiting?
  bool run_timers_ahead(uint32_t max);
  bool has_timers();
  // The bytes at `address` for the document (a script, style sheet, picture, frame: `destination` says which), asked of the service worker in charge of the page first.
  // False if they cannot be had (or the status is 400 or more).
  bool sw_fetch_bytes(StringView address, StringView destination, uint64_t limit, ByteBuffer* out);
  // An element's resource for this page (see ElementFetch.hpp): through the service worker in charge of the page if it answers, else the environment's.
  // *cors_same_origin says whether a canvas may read it back.
  [[nodiscard]] bool fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin);
  // Is `address` of this page's origin (never for a page without one: a file, about:blank)?
  [[nodiscard]] bool same_origin_as_page(StringView address);

  // --- IDomHost: forms
  dom::Node* focused() override;
  dom::Node* entered_frame() override {
    dom::Node* n = active_frame_ ? doc_.by_serial(active_frame_) : nullptr;
    return n && dom::is_connected(n) ? n : nullptr;
  }
  void set_focus(dom::Node* control) override;
  bool activate_control(dom::Node* node) override;
  void show_picker(dom::Node* control) override;
  void submit_form(dom::Node* form, dom::Node* submitter, bool interactive) override;
  void reset_form(dom::Node* form) override;
  bool report_validity(dom::Node* control) override;
  uint32_t window_id() override { return window_id_; }
  uint32_t parent_window_id() override { return parent_ ? parent_->window_id_ : 0; }
  uint32_t top_window_id() override { return root()->window_id_; }
  void load_frames() override { sync_frames(); }
  // Loads the frames that were pointed somewhere, until none is left to load (a load handler can point one again). For a host that does not draw.
  void load_frames_all() { for (int i = 0; i < 1000 && sync_frames(); ++i) {} }
  uint32_t frame_window_id(uint32_t iframe_serial) override;
  bool post_window_message(uint32_t target_window, StringView target_origin, StringView payload, StringView ports) override;
  bool window_request(uint32_t target_window, StringView request, String* reply) override;
  uint32_t new_port_pair() override;
  void move_port(uint32_t port, uint32_t window) override;
  void post_port_message(uint32_t port, StringView payload, StringView ports) override;
  void broadcast(StringView channel, StringView payload) override;
  bool in_frame() override { return parent_ != nullptr; }
  void show_dialog(dom::Node* dialog, bool modal) override;
  void close_dialog(dom::Node* dialog, const char* return_value) override;

  // --- dom::IScriptRunner
  StringView external(uint32_t index, StringView src) override;
  StringView external_script(dom::Node* script, uint32_t index, StringView src) override;
  void external_done(dom::Node* script, uint32_t index) override;
  bool defer(dom::Node* script, uint32_t index) override;
  void run(dom::Node* script, StringView source, String* written) override;
  void run_inline(dom::Node* script, StringView source, String* written, uint32_t line, uint32_t column) override;
  void run_placed(dom::Node* script, StringView source, String* written, script::SourceOrigin origin);

  // --- IStyleSource
  StringView linked(const dom::Node* link_element) override;

 private:
  struct Fetched {
    explicit Fetched(allocators::IAllocator& a) : address(a), text(a) {}
    uint32_t serial = 0;   // the link element (style sheets) or the position (scripts)
    String address, text;
    bool ok = false;       // it was had (an empty file too); false: the fetch failed, or a CORS request was refused
    bool muted = false;    // a script of another origin that was not CORS-same-origin: its errors are muted
  };

  bool start_engine();
  // (paint::IGroupEffects)
  SharedPointer<const paint::IGroupEffect> group_effect(uint32_t node, const Style& style, const paint::EffectBoxes& boxes, const paint::IRect& drawn) override;
  // (ISvgStyles)
  const StyleSheet& svg_sheet() override { return style_sheet(); }
  bool font_face_set(uint32_t index, StringView family, StringView descriptors, StringView sources) override;
  bool font_face_remove(uint32_t index) override;
  int font_source_state(StringView source) override;
  bool font_source_store(StringView source, ConstByteView bytes) override;
  // Tells document.fonts which fonts the last picture loaded and which of its own faces it needs.
  void tell_font_news();
  void load_canvas_fonts();
  font::FontSet* canvas_fonts() override;
  void want_glyphs(font::FontHandle font, StringView text) override;
  uint64_t fonts_version() override { return web_fonts_.version(); }
  bool svg_style(const dom::Node* element, Style* out) override { return computed_style(element, out); }
  uint32_t element_in_svg(uint32_t serial, double fx, double fy) override;
  void event_passes(const dom::Node* target, StringView type, bool bubbles) override;
  bool svg_place(dom::Node* element, SvgPlace* out, double* screen) override;
  bool motion_value(const dom::Node* element, StringView attribute, String* out) override { return objects_.motion_value(doc_, element, attribute, this, out); }
  void find_scroll_target();
  void resolve_scroll_target();
  // Moves what is inside the boxes of `tree` (just laid out) that are scrolled (and scrolls the ones a target is in to it). Keeps where they are. False if memory
  // ran out.
  bool settle_scrolling(layout::BoxTree& tree, layout::FontMeasurer& measurer, paint::ScrollOffset window);
  uint32_t caret_shown_in_ = 0, caret_shown_at_ = 0;   // the text control whose caret was last made to show, and where it was
  void fire_scroll_events();
  // The url() pictures the display list draws (background and mask layers) are fetched before it is painted.
  void fetch_css_images(const paint::DisplayList& list);
  // Loads the @font-face fonts that the text of the list would be drawn with and that are not loaded yet. True if that changed them: the page is laid out again.
  bool load_wanted_fonts(const paint::DisplayList& list, font::FontSet& fonts);
  // Fires `copy`, `cut` or `paste` (a ClipboardEvent with clipboardData) at `target`; true if a listener called preventDefault() (it did the work itself).
  bool fire_clipboard(dom::Node* target, StringView type);
  // Ctrl+A / C / X / V with no text field to work on: the page's own selection and the events.
  void page_clipboard_key(dom::Node* target, char key);
  void deliver_object_events();
  // Forms
  struct Frame;
  class FrameEnv;
  friend class FrameEnv;
  bool sync_frames();   // true when a frame was loaded
  // loading="lazy": finds the frames and pictures, here and in the pages in frames, that wait and have come near what the window shows. They load when the page is drawn next.
  void look_for_lazy();
  bool near_window(uint32_t element);
  bool has_inline_scripts() const;
  // What a page that is in a frame does when it was loaded or changed, whether it is drawn or not: its style sheets, frames and pictures are fetched.
  void settle();
  uint64_t settled_version_ = 0;   // the document's version at the last settle()
  Frame* frame_at(uint32_t iframe);
  void drop_frame_page(Frame& frame);
  // The number the elements of the page in `iframe` (of the pages in its frames: what it has for them as `inner`) have as the tag of their serials here.
  struct FrameTag {
    uint32_t iframe = 0, inner = 0;
  };
  static constexpr uint32_t kMaxFrameTags = dom::kMaxFrameTag - 1, kNoFrameTag = dom::kMaxFrameTag;
  List<FrameTag> frame_tags_;
  uint32_t frame_tag(uint32_t iframe, uint32_t inner);
  // Where the last search ended: the next one mostly looks for the same frame or the one after it.
  uint64_t frame_hint_ = 0;
  uint32_t tag_hint_ = 0;
  // The frames of a window, those in frames included, and how deep they can be nested: each is a page of its own, and a page in a page is loaded and drawn from within
  // the drawing of the one around it (stack).
  static constexpr uint32_t kMaxFrames = 1000, kMaxFrameDepth = 16;
  uint32_t frame_count() const;
  bool holds_address(StringView address) const;   // is this page, or one around it, the one at that address (apart from the fragment)?
  // The frame an element is in (null: in none, or it is gone), and its serial in that page.
  Frame* frame_of(uint32_t node, uint32_t* inside);
  // A place on this page, as one on the page in a frame.
  void into_frame(const Frame& frame, int32_t* x, int32_t* y) const;
  MediaEnvironment frame_media(int32_t width, int32_t height) const;
  void user_scrolls(bool* x, bool* y);   // (a frame: is its page not kept from scrolling by overflow: hidden?)
  // Drawing the frames: their pages are drawn before this one is laid out (their scripts may run, and change it), in the sizes the last layout gave them.
  void draw_frames(font::FontSet& fonts);
  bool measure_frames(const layout::BoxTree& tree);   // true: the size of one is not the one it was drawn in
  // ... and what the picture says about them once they are in its list.
  [[nodiscard]] bool describe_frames(PagePicture* out);
  [[nodiscard]] bool merge_fonts(PagePicture* out);
  bool frame_picture(uint32_t iframe, paint::FramePicture* out) override;
  uint32_t frame_node(uint32_t iframe, uint32_t node) override;
  struct FontPart {   // what merged_fonts_ was made of: the fonts of the page (scope 0) and of those in its frames
    uint32_t scope = 0;
    SharedPointer<const font::WebFontList> list;
  };
  List<FontPart> font_parts_;
  SharedPointer<const font::WebFontList> merged_fonts_;
  void frame_navigate(uint32_t frame_serial, StringView address);
  void frame_post(uint32_t frame_serial, StringView address, StringView content_type, StringView body);
  void deliver_frame(uint32_t frame_serial, StringView address, const char* content_type, StringView body);
  Frame* frame_record(uint32_t frame_serial);
  bool find_named_frame(StringView name, Page** owner, uint32_t* serial);
  bool send_to_target(StringView target, StringView address, const char* content_type, StringView body, bool noopener = false);
  bool window_named(StringView name);   // this window's own window.name (or the <iframe> name of a window without scripts)
  void frame_pick_file(uint32_t frame_serial, uint32_t node_serial, bool multiple);
  void paste_text(dom::Node* control, StringView text);
  // Messages for this window (from windows and message ports) wait here until the next turn of the event loop.
  void queue_window_message(StringView payload, StringView origin, uint32_t source, StringView ports);
  void queue_port_message(uint32_t port, StringView payload, StringView ports);
  void deliver_messages();
  void poll_hub();
  Page* find_window(uint32_t id);
  const String& storage_origin();   // the key of this page's Web Storage (its origin; for a file, the file)
  void claim_ports(StringView ports, uint32_t window);
  void press_focus(dom::Node* node);
  dom::Node* modal_dialog();
 public:
  // The window left fullscreen by itself (the user pressed Escape): the page is told (fullscreenchange).
  void fullscreen_left();
  bool is_fullscreen() const { return fullscreen_stack_.count() > 0; }
  // The user closed the Picture-in-Picture window / changed its size.
  void pip_left();
  void pip_resized(uint32_t width, uint32_t height);
 private:
  void clear_fullscreen();
  // Takes out the fullscreen elements that left the document (the window goes back when none is left; `fullscreenchange` follows).
  void prune_fullscreen();
  void sync_fullscreen_media();
  void fire_fullscreen_change(dom::Node* target);
  bool frame_allows_fullscreen(uint32_t frame_serial);
  List<uint32_t> fullscreen_stack_;   // the elements shown fullscreen, the innermost last (requestFullscreen() on a descendant of the fullscreen element nests)
  uint32_t pip_serial_ = 0;
  void toggle_details(dom::Node* details);
  void close_dialog_text(dom::Node* dialog, StringView value);
  bool fire(dom::Node* target, StringView type, bool bubbles = true, bool cancelable = false, dom::Node* submitter = nullptr);
  void send_form(dom::Node* form, dom::Node* submitter);
  void input_changed(dom::Node* control, bool final_change);
  // `from`: the <iframe> that had it (0: the control that has it). false: there is nothing further that way, and nothing has the focus now.
  bool move_focus(int32_t direction, uint32_t from = 0);
  void toggle_list(dom::Node* select);
  // The calendar or clock of a date or time field (DatePicker): opens it, or closes it if it is open. False if the field has none, or is disabled or read-only.
  bool toggle_picker(dom::Node* field);
  // The handle in the corner of a text area (or another box with `resize`): a press on it starts to change the size, and true is returned.
  bool press_handle(dom::Node* under, int32_t x, int32_t y);
  void drag_handle(int32_t x, int32_t y);
  // Makes the border box of an element as large as that (where its `resize` allows it), through its style attribute as other browsers do.
  void resize_element(dom::Node* element, const Style& style, double width, double height);
  bool in_picker(int32_t x, int32_t y) const;        // is that place of the page in the open panel?
  void picker_did(const DatePicker::Outcome& outcome);
  // The same for the panel of a colour field (ColorPanel). The value changes with every step; `change` fires when it closes.
  bool toggle_colors(dom::Node* field);
  void colors_did(const ColorPanel::Outcome& outcome);
  bool colors_pointer(const PointerInput& input);   // true: the panel took it
  bool colors_pressed_ = false;                     // the press of the click that follows was made in it
  // Typing with the pointer: a press in a text field gives it the focus and puts the caret there, moving on selects (by words after two presses, by lines after
  // three).
  void press_text(dom::Node* under, const PointerInput& input);
  void drag_text(int32_t x, int32_t y);
  void end_text_drag();
  void text_unit(const dom::Node* field, uint32_t at, uint32_t* from, uint32_t* to);   // what one press more or less selects around a place
  struct TextDrag {
    uint32_t node = 0;
    uint8_t unit = 1;                // 1 characters, 2 words, 3 lines
    uint32_t from = 0, to = 0;       // what the press selected
  };
  TextDrag text_drag_;
  static dom::Node* text_control_of(dom::Node* node);   // the text field or area it is (in), or nullptr
  bool laid_out_control(const dom::Node* control, layout::BoxId* out);   // its box in kept_.tree, which is laid out for it if need be
  bool text_place(const dom::Node* field, double x, double y, uint32_t* at);   // the place in its text nearest to a point of the page
  // Moves the caret by lines as they are seen. False if the field was not laid out.
  bool caret_line(dom::Node* field, paint::LineMove move, bool extend);
  void caret_to(dom::Node* field, uint32_t to, bool extend);
  struct CaretGoal {
    uint32_t node = 0, caret = 0;
    layout::LayoutUnit along;
  };
  CaretGoal caret_goal_;             // Up and Down keep to a column
  // A date or time field is filled in part by part. False if the key does nothing there.
  bool date_key(dom::Node* field, FormKey key, char character, uint8_t modifiers);
  void go_to_date_part(dom::Node* field, uint32_t part);
  void fill_date_part(dom::Node* field, uint32_t part, int32_t number);
  struct DateTyping {
    uint32_t node = 0, part = 0, digits = 0;
    int32_t number = 0;
  };
  DateTyping date_typing_;           // the digits typed so far in a part
  void hand_focus_to(uint32_t frame);   // the page in that frame (0: this page itself) is the one that may have the focus
  bool picker_key(FormKey key, char character, uint8_t modifiers);
  // Is the place of the click that is being worked off in the button at the end of the field?
  bool on_picker_button(const dom::Node* field, int32_t x, int32_t y);
  // Where a place of the page is in the border box of an element, transforms taken back. False if it has no box.
  bool place_in_box(uint32_t node, double x, double y, double* inside_x, double* inside_y) const;
  void choose_option(dom::Node* option);
  bool press_key(dom::Node* n, FormKey key, char character, uint8_t modifiers);
  bool key_without_focus(FormKey key, char character, uint8_t modifiers);
  void flush_errors();
  void run_deferred_scripts();
  static bool custom_error(void* context, const dom::Node* control);
  void note_error(StringView text);
  void fetch_pending_styles();
  bool pending_style_link(const dom::Node* link, StringView* href) const;
  void prefetch_resources(StringView html);
  bool resolve(StringView reference, String* out);
  bool fetched_already(const dom::Node* link) const;
  const StyleSheet& style_sheet();

  allocators::IAllocator& allocator_;
  IPageEnvironment& env_;
  bool scripts_enabled_;
  MediaEnvironment media_, rendered_media_;
  String base_{allocator_}, outer_base_{allocator_};   // base_address(): the one of the <base> when the document was at base_version_; outer_base_: from the page around a srcdoc frame
  uint64_t base_version_ = 0;
  String address_, log_, first_error_, title_text_, written_;
  // (Shared with the pictures of the page around this one: they find the links of a frame in it, also when the frame has gone somewhere else. `no_doc_` stands in
  // when there was no memory for it.)
  SharedPointer<ShapeLink> shape_link_;   // to this page, for the pictures of it
  SharedPointer<dom::Document> own_doc_;
  dom::Document no_doc_;
  dom::Document& doc_;
  List<UniquePointer<dom::Document>> extra_documents_;
  List<Fetched> scripts_, sheets_;
  struct Deferred {
    uint32_t script = 0, index = 0;      // the element's serial, its number for external()
  };
  List<Deferred> deferred_;              // scripts that wait for the end of the page
  PartPictures part_pictures_{allocator_};   // (before objects_, which draws with them)
  PageObjects objects_;
  FramePainter painter_{allocator_, objects_};
  uint32_t errors_ = 0;
  // Time spent per phase of the load, in microseconds (see timing_summary).
  struct PhaseTimes {
    uint64_t load = 0, fetch = 0, fetch_count = 0, fetch_bytes = 0, slowest_fetch = 0, script = 0, script_count = 0, slowest_script = 0, events = 0;
    uint64_t styles_fetch = 0, styles = 0, boxes = 0, layout = 0, paint = 0, observers = 0, intersection = 0, observers_end = 0, render = 0;
  } phase_;
  String slowest_fetch_url_{allocator_}, slowest_script_name_{allocator_};
  uint64_t rendered_version_ = 0;
  bool caret_visible_ = true, caret_dirty_ = false;   // the blink phase, and whether it changed since the last render
  bool loading_ = true, engine_failed_ = false, running_deferred_ = false;
  bool hidden_probe_ = false;   // (add_hidden_probe)
  static bool hidden_of(script::Vm& vm, const script::Value& self, const script::Value* args, uint32_t argc, script::Value* result);
  bool scroll_asked_ = false;
  paint::ScrollOffset scroll_request_;   // ... for this
  String referrer_;
  bool fragment_pending_ = false;
  bool hidden_ = false;   // see set_visible()
  struct BoxRect {
    double x = 0, y = 0, width = 0, height = 0, content_width = 0, content_height = 0, padding_left = 0, padding_top = 0, content_left = 0, content_top = 0;
    bool clips = false;   // overflow other than visible
    bool pieces = false;  // an inline box: what its pieces on the lines cover together
    bool window = false;  // it is fixed to the window: (x, y) is a place in the window, not on the page
    uint32_t place = 0;   // places_: what the transforms of the element and of those around it do to the box (0: there are none)
  };
  // The computed style of elements scripts asked for: getComputedStyle walks every ancestor, and each is a pass over all the rules. Kept while the style
  // sheet's rules, the media and the focus are as they were, and until a change could have altered it: an entry is good while its epoch is the document's,
  // the outermost node above it is the same (it was not taken out of the page), and no node on the way up was changed after it was worked out
  // (dom::Node::style_stamp). Keyed by node (the nodes of other documents have serials of their own).
  struct ComputedEntry {
    Style style;
    uint64_t stamp = 0, epoch = 0;
    const dom::Node* top = nullptr;
  };
  Dictionary<const dom::Node*, ComputedEntry> computed_cache_;
  void start_whole_styles();
  uint32_t computed_cache_focus_ = 0;
  static constexpr uint64_t kMaxComputedStyles = 32768;   // (YouTube reads the style of more than 4096 elements over and over: a smaller cache is cleared all the time)
  Dictionary<uint32_t, BoxRect> geometry_;   // node serial -> its box on the page as the last picture laid it out
  struct InlinePiece {
    uint32_t node = 0;
    NodeBox box;          // (in the window, if the element's BoxRect is)
  };
  List<paint::Affine> places_;               // from a place in a box as it was laid out to where it is drawn (the first moves nothing)
  NodeBox bounds_of(uint32_t place, const NodeBox& box) const;   // the rectangle `box`, which is at `place`, takes up on the page as it is drawn
  static NodeBox bounds_under(const paint::Affine& m, const NodeBox& box);   // ... once `m` moved it
  List<InlinePiece> inline_pieces_;          // where the inline elements are on each line
  // The part of a text node that is on one line. What is in it is not kept: it is worked out from the text and the style again when a script asks for a Range.
  struct TextPiece {
    uint32_t node = 0, offset = 0, length = 0;   // the part of the text as the layout has it: layout::collapse_text()
    uint32_t place = 0;                          // places_
    uint32_t next = kNoPiece;                    // the next piece of the same node (once text_first_ is made)
    bool window : 1 = false;                     // it is fixed to the window
    bool first_space : 1 = false;                // the text of the box starts with a space
    bool right_to_left : 1 = false, join_before : 1 = false, join_after : 1 = false;
    NodeBox box;
  };
  static constexpr uint32_t kNoPiece = 0xFFFFFFFFu;
  struct NodeText {                              // a text node as it is laid out
    explicit NodeText(allocators::IAllocator& allocator) : text(allocator) {}
    Style style;
    String text;
  };
  List<TextPiece> text_pieces_;
  Dictionary<uint32_t, uint32_t> text_first_;    // text node -> its first piece (made when it is first asked for: text_indexed_)
  bool text_indexed_ = false;
  uint32_t first_piece(uint32_t node);
  [[nodiscard]] bool laid_out_text(const dom::Node* text, bool first_space, ArrayView<uint32_t> places, NodeText* out);
  static double advance_in(layout::FontMeasurer& measurer, const NodeText& text, const TextPiece& piece, uint64_t bytes);
  paint::HitMap hit_map_;                    // what is under each point (elementFromPoint), and the document version it was made for
  uint64_t hit_version_ = 0;
  bool hits_ready_ = false;
  bool geometry_ready_ = false;
  font::FontSet* layout_fonts_ = nullptr;   // (set_layout_fonts)
  uint64_t geometry_version_ = 0;           // the document version geometry_ was recorded for
  uint32_t geometry_serials_ = 0;           // the nodes made before that layout: serials up to this (a newer node has no box in geometry_ yet)
  uint64_t geometry_done_us_ = 0;           // when the last layout for a script ended, or was refused
  bool geometry_busy_ = false;
  void refresh_geometry(bool force = false, bool hits = false);
  void keep_hits(const paint::DisplayList& list);
  bool ensure_geometry(bool hits = false);   // (hits: hit_map_ too)
  void paint_options(layout::FontMeasurer& measurer, paint::ScrollOffset window, paint::PaintOptions* out);
  bool pictured_ = false;            // there was a picture
  bool load_told_ = false;           // `load` was fired, or is about to be
  bool objects_early_ = false;       // ... and the pictures fetched, before that, because a script measured
  int64_t layout_credit_us_ = kMostLayoutCredit;   // the time layouts for scripts may still take (refresh_geometry)
  static constexpr int64_t kMostLayoutCredit = 2000000;
  paint::ScrollOffset scroll_;
  int32_t extent_left_ = 0, extent_w_ = 0, extent_h_ = 0;   // the size of the page with all that is on it, as it was last laid out
  bool page_sticks_ = false;   // a box of the page sticks to the window: where it is depends on scroll_
  void record_geometry(const layout::BoxTree& tree);
  void record_inline_boxes(const layout::BoxTree& tree, const layout::Box& container, int64_t x100, int64_t y100, bool window, uint32_t place);
  // How far the page is scrolled as its scripts see it (window.scrollTo() holds for them at once, before the window has followed).
  paint::ScrollOffset window_scroll() const { return bindings_ ? paint::ScrollOffset{bindings_->scroll_x(), bindings_->scroll_y()} : scroll_; }
  void mark_target(dom::Node* target);
  uint32_t quiet_node_ = 0;    // the element the pointer is over, where no script hears of it
  uint32_t target_node_ = 0;   // the element the fragment of the address names (:target)
  // The boxes on the page that scroll: where each was scrolled to, what the last layout made of them, and the elements that are to hear of it (`scroll`).
  paint::ScrollOffsets scroll_offsets_;
  List<paint::ScrollArea> scroll_areas_;
  List<uint32_t> scrolled_;
  bool scroll_dirty_ = false;         // one was moved since the last picture ...
  bool geometry_scrolled_ = false;    // ... and since geometry_ was recorded
  bool frame_scrolled_ = false;       // the page in a frame was: this one is drawn again, but its boxes stay where they are
  // The boxes of the last picture, laid out and scrolled. As long as nothing of this page changed (only the pages in its frames did, or the caret blinks) the next
  // picture is painted from them as they are.
  struct MeasuredObject {   // what the boxes of the pictures, videos ... were made for
    uint32_t serial = 0;
    bool known = false;
    ObjectInfo info;
  };
  class MeasuredObjects;
  struct KeptLayout {
    explicit KeptLayout(allocators::IAllocator& a) : tree(a), measured(a) {}
    layout::BoxTree tree;
    bool valid = false;
    bool placed = false;                // the tree is what the geometry was recorded from
    uint64_t version = 0, styles = 0;   // of the document, and style_generation_
    MediaEnvironment media;
    uint32_t focus = 0;
    const font::FontSet* fonts = nullptr;
    SharedPointer<const font::WebFontList> web_fonts;
    List<MeasuredObject> measured;
  };
  KeptLayout kept_;
  bool kept_busy_ = false;            // a picture is being made from it
  bool kept_layout_holds(const font::FontSet& fonts);
  uint64_t style_generation_ = 0;     // the times the text the styles point to was let go
  uint64_t layouts_ = 0;
  bool fonts_dirty_ = false, geometry_fonts_ = false;   // the same for scripts having changed the fonts of the page
  bool fonts_told_ = false;                             // document.fonts knows of a picture ...
  SharedPointer<const font::WebFontList> fonts_news_;   // ... that was drawn with these
  uint32_t scroll_target_ = 0;        // what the picture being made is to show: the element scrollIntoView() or the fragment names
  bool scroll_target_top_ = false;    // (the fragment means the top of the page)
  bool keys_used_ = false;            // the last thing the user did was press a key, not the pointer: the focus is drawn (:focus-visible)
  bool shows(const dom::Node* n);
  uint32_t reveal_node_ = 0;          // the control the Tab key went to: shown, if it is not
  uint32_t scroll_node_ = 0;   // an element scrollIntoView() was called on: its place is worked out when the page is drawn
  ColorPanel colors_{allocator_};
  DatePicker picker_;                                                 // forms: the open calendar or clock
  struct Resizing {                                                   // the element whose handle is held, and where it and the pointer were then
    uint32_t node = 0;
    int32_t x = 0, y = 0;
    double width = 0, height = 0;
    Style style;
  } resizing_;
  bool clicking_ = false;                                             // a click of the pointer is being worked off, at ...
  int32_t click_x_ = 0, click_y_ = 0;
  uint32_t focus_ = 0, open_select_ = 0, invalid_node_ = 0;   // forms: the focused control, the open list, the control a submit stopped at
  struct Message {
    explicit Message(allocators::IAllocator& a) : payload(a), origin(a), ports(a) {}
    bool to_port = false;
    uint32_t port = 0, source = 0;
    String payload, origin, ports;
  };
  struct PortHome {
    uint32_t port, window;
  };
  List<UniquePointer<Frame>> frames_;
  // The pages of <iframe>s that left the document after another window was given script objects of theirs: a function taken from a frame can still be
  // called when the frame is gone (scripts make a frame just to take untouched built-ins from it, and remove it at once). Nothing is loaded, drawn or
  // timed for such a page any more; its script only answers the windows that hold its objects. The last few are kept.
  List<UniquePointer<Frame>> detached_frames_;
  static constexpr uint64_t kMaxDetachedFrames = 4;
  bool lent_objects_ = false;   // a script of another window has asked this page's script for something (window_request)
  void retire_frame(UniquePointer<Frame> frame);
  List<Message> messages_;
  Page* parent_ = nullptr;
  uint32_t frame_serial_ = 0, depth_ = 0;
  uint64_t instruction_limit_ = 192000000, memory_limit_ = 768u << 20;   // (big sites boot in tens of millions of instructions and some 150 MB: YouTube's bundle alone is 10 MB of script; its search results take over 64 million in one event and keep 320 MB alive, and with the limit only a little above that it collects every few hundred milliseconds)
  uint32_t window_id_ = 1, next_window_id_ = 2;           // (the top page numbers the windows of its frames)
  List<PortHome> frame_windows_;                           // (the window number of each <iframe>, by the node's serial, made when first asked for)
  uint32_t next_port_ = 1;
  List<PortHome> port_homes_;                              // (kept by the top page: which window each message port is in)
  uint32_t hub_id_ = 0;
  uint64_t hub_seen_ = 0;
  ServiceWorkerHub* sw_hub_ = nullptr;   // set for the page that is a service worker's scope
  uint32_t sw_worker_ = 0, sw_client_ = 0;
  UniquePointer<CacheStore> own_caches_;   // for an environment without a store of its own
  UniquePointer<PageObjectEnv> object_env_;   // what the page's pictures and videos fetch through (kept: PageObjects holds on to it)
  IObjectEnvironment& object_environment();
  void deliver_sw_events();
  bool load_document(StringView html);
  bool fetch_text_via_sw(StringView address, const char* destination, uint64_t limit, String* text);
  // A classic script fetched without CORS (through the service worker if one is in charge): its text and whether it is CORS-same-origin for the page.
  [[nodiscard]] bool fetch_script_text(StringView address, String* text, bool* cors_same_origin);
  String storage_origin_;
  String state_json_;           // history.state: the state of the entry this page is on, as JSON
  bool has_state_ = false;
  uint64_t controls_version_ = 0;
  bool controls_cached_ = false;
  String focus_value_, invalid_text_;                         // (what the focused control held when it got the focus; what to tell about the invalid one)
  // the style sheets as of now, for getComputedStyle
  StyleSheet style_cache_;
  List<uint32_t> canvas_wanted_;  // of them, those that text on a canvas needs
  PageFonts web_fonts_;          // what its @font-face rules say (read with the rules)
  uint32_t pointer_node_ = 0;
  bool pointer_pressed_ = false;
  // Pointer events: the element the pointer is over and the one that has captured it (serials), where it was last, the <iframe> it is in, and the one it was pressed in (whose
  // page has it until the button is let go; kOwnPage: this page) ...
  uint32_t over_node_ = 0, captured_node_ = 0;
  static constexpr uint32_t kOwnPage = UINT32_MAX;
  uint32_t pointer_frame_ = 0, press_frame_ = 0;
  uint32_t active_frame_ = 0;   // the <iframe> that was clicked in last (0: the page itself): keys go to its page
  int32_t pointer_x_ = 0, pointer_y_ = 0;
  bool pointer_seen_ = false;
  bool mouse_suppressed_ = false;      // the page prevented pointerdown: no mouse events until the button is let go
  bool press_prevented_ = false;       // ... or mousedown: the press does not move the focus
  uint8_t press_clicks_ = 1;           // the press that led to the next click() is the how manieth in a row
  void pointer_crossed(dom::Node* from, dom::Node* to, EventInit init);
  [[nodiscard]] bool fire_pointer(dom::Node* target, const char* type, const EventInit& init);
  struct Socket {
    uint32_t id = 0;
    UniquePointer<IWebSocket> socket;
  };
  List<Socket> sockets_;
  List<uint32_t> rtc_ids_, rtc_sources_;   // the connections this page made, and the microphones it opened   // the peer connections this page made (let go of with it)
  class WorkerEnv;
  struct WorkerRuntime;
  List<UniquePointer<WorkerRuntime>> workers_;
  uint32_t next_worker_ = 1;
  // Set for the page that is the global scope of a dedicated worker: the page that made the worker, and what it keeps about it.
  Page* worker_owner_ = nullptr;
  WorkerRuntime* worker_runtime_ = nullptr;
  uint32_t worker_depth_ = 0;   // (a worker may start workers of its own, a few levels deep)
  static constexpr uint64_t kMaxWorkers = 16;   // (to a page or a worker: each is a script engine with the web platform in it)
  void run_dedicated_worker(StringView source, bool module);
  Page* find_worker_window(uint32_t id);
  bool worker_runtime_closed() const;
  void script_error(StringView text);
  uint32_t next_socket_ = 1;
  IWebSocket* socket_of(uint32_t id);
  uint64_t style_cache_version_ = 0;
  uint64_t style_sources_ = 0;   // style_sources_fingerprint() of what style_cache_ was read from
  MediaEnvironment style_cache_media_;
  bool style_cache_valid_ = false;
  // what the scripts run in (destroyed first)
  UniquePointer<script::Engine> engine_;
  UniquePointer<DomBindings> bindings_;
};

}  // namespace browser
