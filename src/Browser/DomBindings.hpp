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

// The DOM as scripts see it: window, document, nodes and elements (with the properties and methods pages use - tree walking and changing, attributes, class
// lists, dataset, inline style, innerHTML / outerHTML / textContent, querySelector and the other lookups, getComputedStyle, matchMedia), events (listeners, the capture
// and bubble phases, preventDefault, stopPropagation, the Event constructors, on* handlers, the standard page events), location and history, storage
// (localStorage, sessionStorage), timers, DOMParser and the small parts of the platform pages expect (navigator, screen, performance, btoa, URI coding).
//
// Nodes are wrapped in host objects (see script::HostClass): a wrapper stands for one node for as long as the page lives, so `a === b` works. The
// collections that the DOM calls live (childNodes, getElementsByTagName, ...) are arrays made when asked for. What is not here: layout (sizes and positions
// are zero), the network (XMLHttpRequest, fetch), observers that report (MutationObserver and the like exist but never fire), forms as controls, canvas.
#pragma once
#include "Browser/Css.hpp"
#include "Browser/Fetcher.hpp"
#include "Browser/Media.hpp"
#include "Browser/ObjectTypes.hpp"
#include "Dom/Dom.hpp"
#include "Kernel/Sync.hpp"
#include "Script/Vm.hpp"

namespace browser {

// __encoding_label and __decode_legacy: the legacy text encodings for TextDecoder (the main page and the workers both define them).
void install_text_encoding_natives(script::Vm& vm);

class PageObjects;
class CacheStore;
class ServiceWorkerHub;

// A set of named strings: localStorage and sessionStorage. Shared by every page of one origin, and the pages run on threads of
// their own (as CacheStore says), so every access takes the lock: text is copied out under it, and nothing keeps a view into
// the lists, which grow and shrink.
class StorageArea {
 public:
  explicit StorageArea(allocators::IAllocator& allocator) : allocator_(allocator), keys_(allocator), values_(allocator) {}
  uint32_t count() const {
    kernel::ScopedMutex lock(mutex_);
    return static_cast<uint32_t>(keys_.count());
  }
  // The key at `index` ("" beyond the end).
  String key(uint32_t i) const {
    kernel::ScopedMutex lock(mutex_);
    String out(allocator_);
    if (i < keys_.count()) out.assign(keys_[i].view());
    return out;
  }
  // Copies the value of `key` into `*value` (under the lock, so it outlives any concurrent change). False if there is none.
  bool get(StringView key, String* value) const;
  // False if memory ran out or the storage limit (about 5 MB) was passed.
  bool set(StringView key, StringView value);
  bool remove(StringView key);
  void clear() {
    kernel::ScopedMutex lock(mutex_);
    if (keys_.count() != 0) ++version_;
    keys_.clear();
    values_.clear();
  }
  // Goes up with every change (for whoever saves the storage), and the bytes it holds (keys and values).
  uint64_t version() const {
    kernel::ScopedMutex lock(mutex_);
    return version_;
  }
  uint64_t bytes() const;
  // The value at `index` ("" beyond the end).
  String value_at(uint32_t i) const {
    kernel::ScopedMutex lock(mutex_);
    String out(allocator_);
    if (i < values_.count()) out.assign(values_[i].view());
    return out;
  }

 private:
  allocators::IAllocator& allocator_;
  List<String> keys_, values_;
  uint64_t version_ = 0;
  mutable kernel::Mutex mutex_;   // (the pages of the origin share this area on their own threads)
};

// What a page puts on the clipboard in one go: plain text, html and a picture (PNG bytes); `has_` says which are given.
struct ClipboardData {
  bool has_text = false, has_html = false, has_image = false;
  StringView text, html, image_png;
};

// What the bindings need from the page they live in.
class IDomHost {
 public:
  virtual const MediaEnvironment& media() = 0;
  virtual StringView address() = 0;                            // where the page is from (with any #hash set by script)
  virtual StringView base_address() { return address(); }       // what its addresses are relative to: that, or what its <base href> says
  virtual void navigate(StringView address, bool replace) = 0; // location.assign / href = / replace
  // Following a link (<a>, <area>) whose target is `target` ("" for none): the window the name says shows the page.
  virtual void navigate_target(StringView address, StringView target, bool noopener) { (void)target; (void)noopener; navigate(address, false); }
  virtual void set_hash(StringView hash) = 0;                  // location.hash = : no new page
  virtual void reload() = 0;
  virtual void history_go(int32_t delta) = 0;
  virtual uint32_t history_length() = 0;
  // history.pushState() / replaceState(): the address, and the state as JSON text (`has_state` false: none). history.state reads the entry the page is on.
  virtual void push_state(StringView address, StringView state_json, bool has_state, bool replace) = 0;
  virtual bool history_state(String* json) = 0;
  // The Navigation API's view of the session history (see IPageEnvironment), window.open() and window.close(), document.referrer, and Element.scrollIntoView().
  virtual bool history_entries(String* json, int64_t* index) { (void)json; (void)index; return false; }
  virtual void set_navigation_state(StringView json, bool has_state) { (void)json; (void)has_state; }
  virtual void history_go_to_key(uint64_t key) { (void)key; }
  virtual bool open_window(StringView address, StringView target, bool noopener) { (void)address; (void)target; (void)noopener; return false; }
  virtual void close_window() {}
  virtual StringView referrer() { return StringView(); }
  virtual void scroll_node_into_view(dom::Node* node) { (void)node; }
  // An element whose box scrolls what is in it: where it is, and how far it goes (pixels); the size of what it shows. False if it is no such box.
  struct ScrollBox {
    int32_t x = 0, y = 0, max_x = 0, max_y = 0, width = 0, height = 0;
    int32_t min_x = 0;   // (below 0 where the content runs from right to left)
  };
  virtual bool scroll_box(dom::Node* node, ScrollBox* out) { (void)node; (void)out; return false; }
  virtual void scroll_box_to(dom::Node* node, int32_t x, int32_t y) { (void)node; (void)x; (void)y; }
  // Where the element is on the page as it is laid out now (while the page is still being read: what is there of it), in CSS pixels: x, y, width, height of its border box from the top left of the document, then
  // the width and height of its content box (0 for an inline box that is not replaced) and the padding at its left and top. False
  // if it has no box (display: none, not in the document) or there is nothing to lay text out with; layout_ready() says whether there was a picture of the page.
  virtual bool node_rect(dom::Node* node, double* rect8) { (void)node; (void)rect8; return false; }
  // The boxes an element is drawn in: one, or for an inline element one on each line it is on, where they are on the page once the transforms of the element and of
  // those around it moved them (node_rect() is the layout, before that): for a turned box the upright rectangle around it. False if it has none; `*out` is empty then.
  struct NodeBox {
    double x = 0, y = 0, width = 0, height = 0;
  };
  virtual bool node_boxes(dom::Node* node, List<NodeBox>* out) { (void)node; (void)out; return false; }
  // The rectangle all of them are in (CSSOM View's bounding client rect, on the page). False if it has none.
  virtual bool node_bounds(dom::Node* node, NodeBox* out) { (void)node; (void)out; return false; }
  // Where the characters [from, to) of a text node are (bytes of its text), one rectangle for each line they are on; with from == to the place between two
  // characters, which has no width. Empty if the text is not shown. False if memory ran out.
  [[nodiscard]] virtual bool text_boxes(dom::Node* text, uint32_t from, uint32_t to, List<NodeBox>* out) { (void)text; (void)from; (void)to; (void)out; return false; }
  // The place between two characters of a text node that is nearest to viewport position (x, y), in the element that is seen there. False if there is none.
  // What is at a point of the window if that is a form control: it, and for one that is typed in the place in its text (bytes of what it shows) and where its caret is.
  struct ControlPlace {
    dom::Node* control = nullptr;
    bool typed_in = false;
    uint32_t at = 0;               // in UTF-16
    double x = 0, y = 0, height = 0;
  };
  [[nodiscard]] virtual bool control_at_point(double x, double y, ControlPlace* out) { (void)x; (void)y; (void)out; return false; }
  [[nodiscard]] virtual bool text_at_point(double x, double y, dom::Node** text, uint32_t* at) { (void)x; (void)y; (void)text; (void)at; return false; }
  // Does the element's box (the last picture's) cut off what sticks out of it (overflow other than visible)? -1 if it has no box there.
  virtual int node_clips(dom::Node* node) { (void)node; return -1; }
  virtual bool layout_ready() { return false; }
  // document.fonts (see PageFonts): the face at `index` of the ones scripts added (one past the last: a new one) comes from `sources` (one on each line: an address,
  // "local:" and a name, or "buffer:" and a number that font_source_store() gave bytes to), with what `descriptors` says in CSS (weight, style ...); and one taken out.
  virtual bool font_face_set(uint32_t index, StringView family, StringView descriptors, StringView sources) { (void)index; (void)family; (void)descriptors; (void)sources; return false; }
  virtual bool font_face_remove(uint32_t index) { (void)index; return false; }
  // What is known of such a source (0 nothing yet, 1 it is a font, 2 it could not be had or is none), and what a script got from it: true if it is a font this
  // system can use. For "" the bytes are only looked at; for a "local:" source they are not needed.
  virtual int font_source_state(StringView source) { (void)source; return 0; }
  virtual bool font_source_store(StringView source, ConstByteView bytes) { (void)source; (void)bytes; return false; }
  // document.elementsFromPoint(): the elements under viewport position (x, y), in CSS pixels, as the page is now, front to back, each once (what
  // pointer-events: none or a clip hides is left out; the root element is last). False if the point is outside the viewport.
  [[nodiscard]] virtual bool elements_at_point(double x, double y, List<dom::Node*>* out) { (void)x; (void)y; (void)out; return false; }
  virtual void alert(StringView text) = 0;
  virtual bool confirm(StringView text) = 0;
  virtual void scroll_to(int32_t x, int32_t y) = 0;   // scrollTo(): the position in CSS pixels
  // How large the page is with all that is on it. False while there is nothing to lay it out with.
  virtual bool page_extent(int32_t* width, int32_t* height, int32_t* left) { (void)width; (void)height; (void)left; return false; }   // (left: 0, or less for a page that goes on to the left)
  // Fullscreen API: can the window do it; the element shown fullscreen (nullptr: none); make an element fullscreen (false if the window would not); leave it.
  // Picture-in-Picture: can the browser do it; the video shown in the window (nullptr: none); put a video in it (0 done, 1 not supported, 2 invalid state: the video has
  // nothing to show yet or is not a video, 3 not allowed: disablePictureInPicture; `width` and `height` get the window's size); take it out.
  virtual bool pip_supported() { return false; }
  virtual dom::Node* pip_element() { return nullptr; }
  virtual int pip_request(dom::Node* video, uint32_t* width, uint32_t* height) { (void)video; (void)width; (void)height; return 1; }
  virtual void pip_exit() {}
  // The text on the clipboard (navigator.clipboard): false if there is none / no clipboard.
  virtual bool clipboard_read(String* text) { (void)text; return false; }
  virtual void clipboard_write(StringView text) { (void)text; }
  // The rest of the clipboard (navigator.clipboard.read() / write()): the formats on it as a comma separated list of MIME types, the bytes of one, and a write of text,
  // html and / or a PNG picture (false if it did not work).
  virtual void clipboard_formats(String* csv) { csv->clear(); }
  virtual bool clipboard_read_format(StringView format, String* bytes) { (void)format; (void)bytes; return false; }
  virtual bool clipboard_write_items(const ClipboardData& data) { (void)data; return false; }
  virtual bool fullscreen_supported() { return false; }
  virtual dom::Node* fullscreen_element() { return nullptr; }
  virtual bool fullscreen_request(dom::Node* element) { (void)element; return false; }
  virtual void fullscreen_exit() {}
  // The style of an element as it is drawn now (false if the page cannot say).
  virtual bool computed_style(const dom::Node* element, Style* out) = 0;
  // The style of a pseudo-element (::before, ::after) of an element, as the rules for it give it (false if the page cannot say).
  virtual bool computed_pseudo_style(const dom::Node* element, PseudoElement pseudo, Style* out) { (void)element; (void)pseudo; (void)out; return false; }
  // The style sheet that computed_style() worked against: what the TextRefs of a Style point into, and the readers for list valued properties (font-family,
  // box-shadow, transform ...). nullptr if the host has none.
  virtual const StyleSheet* computed_style_sheet() { return nullptr; }
  // See IObjectEnvironment::video_decode_accelerated.
  virtual bool video_decode_accelerated(StringView codec, uint32_t width, uint32_t height) { (void)codec; (void)width; (void)height; return false; }
  // A new document made from html text (DOMParser); owned by the host. nullptr if memory ran out.
  virtual dom::Document* parse_document(StringView html) = 0;
  // The Web Storage of the page's origin. After a change that is visible (a new value, a removed key, a cleared area) the other pages of the origin are told.
  virtual StorageArea& local_storage() = 0;
  virtual StorageArea& session_storage() = 0;
  virtual void storage_changed(bool session, const String* key, const String* old_value, const String* new_value) = 0;
  // document.cookie: what scripts of this page can read, and what a script's assignment does (the cookie jar of the browser, for this page's address).
  virtual void cookie_get(String* out) = 0;
  virtual void cookie_set(StringView text) = 0;
  // The Cookie Store API: the cookies a script of the page can see for `url` (relative to the page; "" for the page itself; only the page's own origin), one per line,
  // fields separated by tabs: name, value, domain, path, expires (ms since 1970, -1 for a session cookie), secure, sameSite (0 none given, 1 lax, 2 strict, 3 none), partitioned, hostOnly.
  // And a Set-Cookie string stored as document.cookie would: true if the cookie was kept (or removed an older one).
  virtual void cookie_details(StringView url, String* out) { (void)url; (void)out; }
  virtual bool cookie_write(StringView text) { (void)text; return false; }
  // fetch() and XMLHttpRequest: sends a request (cookies, redirects and the cross-origin rules included; see Fetcher.hpp). False (with response->error) if it failed.
  // May be called on a worker thread, several at a time (asynchronous requests run in parallel).
  virtual bool http_request(const FetchOptions& options, NetResponse* response) = 0;
  // The text of a classic script that script put into the document (<script src> without crossorigin): fetched the way the parser fetches one, without
  // CORS (a script of another site that sends no Access-Control-Allow-Origin still runs) and through the page's service worker. False if it failed.
  // *cors_same_origin: whether it is CORS-same-origin for the page (when it is not, its errors are muted).
  virtual bool fetch_classic_script(StringView address, String* text, bool* cors_same_origin) {
    (void)address; (void)text;
    *cors_same_origin = false;
    return false;
  }
  // An answer that http_request() returned reaches the script (always on the script thread): what has to be done on that thread (Clear-Site-Data of storage).
  virtual void http_answered(const NetResponse& response) { (void)response; }
  // The origin of the page ("https://example.com", or "null" for a file or a page without an address).
  virtual void page_origin(String* out) = 0;
  // Compiles the code of an on* attribute (or a javascript: address) into a function taking `event`. False (with a message sent to console) if it does not
  // compile; the function is not kept alive by this: the caller stores it where the script engine can see it.
  virtual bool compile_handler(StringView code, script::Value* function) = 0;
  // Evaluates `source`, a script that is one function expression, into that function (the event handlers of attributes build theirs with the scope chain HTML
  // gives them). False (with a message sent to console) if it does not compile; the function is not kept alive by this.
  virtual bool compile_function(StringView source, script::Value* function) { (void)source; (void)function; return false; }
  // The pictures, videos and canvases of the page.
  virtual PageObjects& objects() = 0;
  // An event is on its way to an element (animations in drawings may wait for it), and what those make of an attribute (PageObjects::motion_value).
  virtual void event_passes(const dom::Node* target, StringView type, bool bubbles) { (void)target; (void)type; (void)bubbles; }
  // Where an element of a drawing is in it, and (`screen`, unless it is null: a b c d e f) what takes its user space to the page as it is drawn. False if it is not shown.
  virtual bool svg_place(dom::Node* element, SvgPlace* out, double* screen) { (void)element; (void)out; (void)screen; return false; }
  virtual bool motion_value(const dom::Node* element, StringView attribute, String* out) { (void)element; (void)attribute; (void)out; return false; }
  // --- Forms (what is not in the tree: the focus, the open list, the submission)
  virtual dom::Node* focused() = 0;
  // The <iframe> whose page the user is in, or nullptr.
  virtual dom::Node* entered_frame() { return nullptr; }
  // Moves the focus to a control (nullptr: nowhere); blur / focus / change events follow.
  virtual void set_focus(dom::Node* control) = 0;
  // What a click does to a control, a label or an option (checks a box, presses a button, opens a list ...). True if the node was one of those.
  virtual bool activate_control(dom::Node* node) = 0;
  // input.showPicker(): the calendar or clock of a date or time field, the list of a select, the file dialog. Nothing for a control that has none.
  virtual void show_picker(dom::Node* control) { (void)control; }
  // Submits a form. `interactive`: as a click on a submit button does (the constraints are checked, `submit` fires and may stop it); otherwise as
  // form.submit() does (it just goes). Reports a constraint that is broken with `invalid` events and a message by the control.
  virtual void submit_form(dom::Node* form, dom::Node* submitter, bool interactive) = 0;
  // form.reset(): a cancelable `reset` event, then every control goes back to its markup.
  virtual void reset_form(dom::Node* form) = 0;
  // <dialog>: show(), showModal() and close(returnValue) (nullptr: leave the return value as it was); `close` fires when it was open.
  virtual void show_dialog(dom::Node* dialog, bool modal) = 0;
  virtual void close_dialog(dom::Node* dialog, const char* return_value) = 0;
  // Windows and messages. Every page of a tab (the page itself and its frames) has a window number. A message (already serialized) goes to the window with that
  // number if the target origin allows ("*" for any, "/" for the sender's own, otherwise an origin) as a task; `ports` lists the ids of the message ports that
  // go with it (comma separated).
  virtual uint32_t window_id() = 0;
  virtual uint32_t parent_window_id() = 0;   // 0: none
  virtual uint32_t top_window_id() = 0;
  virtual void load_frames() = 0;   // the pages of the <iframe>s that are in the document and not loaded yet are loaded now
  virtual uint32_t frame_window_id(uint32_t iframe_serial) = 0;   // the window of the page in that <iframe> (0: none)
  virtual bool post_window_message(uint32_t target_window, StringView target_origin, StringView payload, StringView ports) = 0;
  // A request to the script of another window of the tab (a frame, the page around it): `request` is text made by the built-in script, which the script of that window
  // answers in `reply`. False if there is no such window or it has no script.
  virtual bool window_request(uint32_t target_window, StringView request, String* reply) = 0;
  // Message ports: a pair of ids is made (the second is the first plus one); a port lives in the window that has it; a message to a port goes to its window.
  virtual uint32_t new_port_pair() = 0;
  virtual void move_port(uint32_t port, uint32_t window) = 0;
  virtual void post_port_message(uint32_t port, StringView payload, StringView ports) = 0;
  // BroadcastChannel: a message (serialized) for the other pages of the origin.
  virtual void broadcast(StringView channel, StringView payload) = 0;
  virtual bool in_frame() = 0;
  // WebSockets. ws_open() returns the id of a connection (0 and *error set when it cannot be made); the page drives it with ws_poll() and reads with
  // ws_state() (0 connecting, 1 open, 2 closing, 3 closed) and ws_receive().
  virtual uint32_t ws_open(StringView url, StringView protocols, String* error) {
    (void)url;
    (void)protocols;
    error->assign("This browser cannot open WebSockets.");
    return 0;
  }
  virtual int ws_state(uint32_t id) { (void)id; return 3; }
  virtual bool ws_send(uint32_t id, bool text, ConstByteView data) { (void)id; (void)text; (void)data; return false; }
  virtual void ws_close(uint32_t id, uint16_t code, StringView reason) { (void)id; (void)code; (void)reason; }
  virtual bool ws_receive(uint32_t id, bool* text, ByteBuffer* data) { (void)id; (void)text; (void)data; return false; }
  virtual void ws_info(uint32_t id, String* protocol, uint16_t* code, String* reason, bool* opened) { (void)id; (void)protocol; (void)code; (void)reason; (void)opened; }
  virtual void ws_release(uint32_t id) { (void)id; }
  // WebRTC: peer connections made and driven by name (see IRtcService). rtc_available() says whether the browser has the machinery at all.
  virtual bool rtc_available() { return false; }
  virtual uint32_t rtc_create(StringView ice_servers, String* error) {
    (void)ice_servers;
    error->assign("NotSupportedError: This browser cannot make peer connections");
    return 0;
  }
  virtual bool rtc_op(uint32_t id, StringView name, StringView a, StringView b, ConstByteView bytes, int64_t n1, int64_t n2, String* out) {
    (void)id; (void)name; (void)a; (void)b; (void)bytes; (void)n1; (void)n2;
    out->assign("InvalidStateError: The connection is gone");
    return false;
  }
  virtual void rtc_release(uint32_t id) { (void)id; }
  // Web Workers: a worker is a global scope of its own (a script engine with the web platform, no document) that the page owns. worker_start() runs `source`
  // in it, as a module if `module` (0 and *error set when that cannot be done); worker_post() hands it a message (serialized; `ports` are the numbers of the
  // message ports that go with it, comma separated); worker_pump() lets it run (messages in, timers) and collects what it says, which worker_next_event()
  // gives one at a time: kind 0 a message (text, ports), 1 an uncaught error (text), 2 the worker closed itself, 3 its script could not be compiled or loaded.
  virtual uint32_t worker_start(StringView source, StringView url, StringView name, bool module, String* error) {
    (void)source;
    (void)url;
    (void)name;
    (void)module;
    error->assign("This browser cannot run workers.");
    return 0;
  }
  virtual void worker_post(uint32_t id, StringView message, StringView ports) { (void)id; (void)message; (void)ports; }
  virtual void worker_terminate(uint32_t id) { (void)id; }
  virtual void worker_pump() {}
  virtual bool worker_next_event(uint32_t* id, uint32_t* kind, String* text, String* ports) { (void)id; (void)kind; (void)text; (void)ports; return false; }
  // The other side: is this the global scope of a dedicated worker, and what the worker says to the page that owns it (a message, an error nothing in the
  // worker handled, close()). worker_scope_name() is the name the page gave it. worker_scope_blob() asks the owner for the bytes behind a blob: address made there.
  virtual bool worker_scope() { return false; }
  virtual StringView worker_scope_name() { return StringView(); }
  virtual void worker_scope_post(StringView message, StringView ports) { (void)message; (void)ports; }
  // (`unusable`: the script of the worker could not be compiled, or what it imports could not be had - it never ran)
  // `filename` is the script the error is from, when the scope knows.
  virtual void worker_scope_fail(StringView text, bool unusable, StringView filename) { (void)text; (void)unusable; (void)filename; }
  virtual void worker_scope_close() {}
  virtual bool worker_scope_blob(StringView address, String* wire) { (void)address; (void)wire; return false; }
  // Service workers and the Cache API. service_workers() is the hub of the browser (nullptr: none); service_worker_client() is the id of this document there (0: it is not one
  // that service workers know); service_worker_id() is not 0 when this page is the global scope of that worker. cache_store() holds the caches of every origin.
  virtual ServiceWorkerHub* service_workers() { return nullptr; }
  virtual uint32_t service_worker_client() { return 0; }
  virtual uint32_t service_worker_id() { return 0; }
  virtual CacheStore& cache_store() = 0;
  // Shows what is wrong with a control (reportValidity()); true if nothing is.
  virtual bool report_validity(dom::Node* control) = 0;

 protected:
  IDomHost() = default;
  ~IDomHost() = default;
};

// What the listeners for `wheel` of a page mean for scrolling with it: none, they hear of it, or they may prevent it.
enum class WheelInterest : uint8_t { None, Told, Asked };

struct EventInit {
  bool bubbles = true, cancelable = true;
  double detail = 0, client_x = 0, client_y = 0;
  int button = 0;                 // (-1: no button changed, as in a pointermove)
  // Pointer and mouse events: the buttons held (1 left, 2 right, 4 middle), where in the page (clientX / clientY plus how far it is scrolled), how far the
  // pointer moved since the last event, and the element it came from or goes to (relatedTarget of over, out, enter and leave).
  int buttons = 0;
  double scroll_x = 0, scroll_y = 0, movement_x = 0, movement_y = 0;
  dom::Node* related = nullptr;
  double offset_x = 0, offset_y = 0;   // offsetX / offsetY: where in the target's box, when has_offset (else: as clientX / clientY)
  bool has_offset = false;
  bool composed = true;
  double wheel_x = 0, wheel_y = 0;   // a wheel event: deltaX and deltaY, in CSS pixels
  // Keyboard events: key ("a", "Enter", "Backspace" ...; empty for other events), keyCode, and the modifiers held.
  char key[16] = {0};
  double key_code = 0;
  bool ctrl = false, shift = false, alt = false;
  // A submit event: the button that was pressed (nullptr: none).
  dom::Node* submitter = nullptr;
  // A message event: what was sent and where from.
  StringView message_data, message_origin;
};

class DomBindings {
 public:
  DomBindings(script::Vm& vm, dom::Document& document, IDomHost& host);
  ~DomBindings();
  DomBindings(const DomBindings&) = delete;
  DomBindings& operator=(const DomBindings&) = delete;

  // Defines everything on the global object. False if memory ran out.
  bool install();
  // Marks the prototypes of the DOM interfaces the built-in scripts left on the global object (call it once they have run, before the page's scripts). What a node
  // answers itself (firstChild, textContent ...) stands for an accessor on these; a prototype the page puts in front of them (a custom element's class, ShadyDOM's
  // ShadyRoot that a fragment is given with __proto__ =) is looked at first, as in a browser.
  void mark_interfaces();
  // The page's picture has been made (it is on screen): the WebGL canvases in the document drawn on since the last one, without preserveDrawingBuffer,
  // have their drawing buffers cleared (WebGL 2.2), while they go on showing what was drawn.
  void frame_composited();

  // Calls a global function that the page's built-in scripts define (a "hook") with these arguments: how the browser delivers the events that are made out of
  // script values (a message with its data, a storage change). False if there is no such function or it threw (counted like a listener that threw).
  struct HookArg {
    enum class Kind : uint8_t { Null, Bool, Number, String, Node } kind = Kind::Null;
    dom::Node* node = nullptr;
    bool boolean = false;
    double number = 0;
    StringView text;
    static HookArg null() { return HookArg(); }
    static HookArg of(bool b) { HookArg a; a.kind = Kind::Bool; a.boolean = b; return a; }
    static HookArg of(double n) { HookArg a; a.kind = Kind::Number; a.number = n; return a; }
    static HookArg of(StringView s) { HookArg a; a.kind = Kind::String; a.text = s; return a; }
    static HookArg of(dom::Node* n) { HookArg a; a.kind = Kind::Node; a.node = n; return a; }
  };
  // `result` (optional) gets the value the function returned as text ("" for undefined and null).
  bool call_hook(StringView name, const HookArg* args, uint32_t count, String* result = nullptr);
  // An error no listener was running for (a script as it starts, a timer): the error event of the global scope. True if it was cancelled (window.onerror
  // returned true, or a listener called preventDefault()): the error is then not reported.
  [[nodiscard]] bool fire_error(StringView text);
  // The same, as a task of its own: it runs when the event loop gets to it (the next timer turn), not now.
  void schedule_hook(StringView name, const HookArg* args, uint32_t count);

  // Fires an event of that type at a node (nullptr: the window); true unless a listener called preventDefault(). Listeners that throw are counted and
  // the first message kept (take_error()).
  bool dispatch(dom::Node* target, StringView type, const EventInit& init = EventInit());
  // Pointer capture: the element that gets the events of the pointer wherever it is (setPointerCapture(); its serial, 0: none). A script can only take it while
  // a button is held, which is what set_pointer_buttons() tells.
  uint32_t pointer_capture() const;
  void clear_pointer_capture();
  void set_pointer_buttons(int buttons);
  // What a click on a node does when no listener stopped it: follows a link, toggles a check box. (Called by element.click() and by the browser after
  // dispatch(node, "click") returned true.)
  void activate(dom::Node* node);
  // The checkbox or radio button that the last click event already changed, if any (the dispatch checks it before the listeners run); asked once.
  dom::Node* take_pre_activated();
  // What setCustomValidity() was given for a control ("" if nothing).
  bool custom_validity(const dom::Node* control, String* message);
  // Does the page listen for keys wherever the focus is (on its window, document, root element or body)?
  bool hears_keys();
  WheelInterest wheel_interest();
  // The window's listeners for keydown so far are the browser's own, which do not count for hears_keys(). After the library of the page has run.
  void own_key_listeners();
  // The element whose script is running now (document.currentScript).
  void set_current_script(dom::Node* script);
  // document.readyState, and the window's numbers (innerWidth ...) from the media environment.
  void set_ready_state(StringView state);
  // document.hidden / visibilityState before any script runs (no event); later changes go through the page's __page_visibility hook.
  void set_hidden(bool hidden);
  // The page was scrolled (by the user or a script) to this position: window.scrollX and window.scrollY follow.
  void set_scroll(int32_t x, int32_t y);
  int32_t scroll_x() const;
  int32_t scroll_y() const;
  void update_window_metrics();
  // Looks at the media queries that matchMedia gave out: those whose answer changed get their change listeners called. Returns how many changed.
  uint32_t media_changed();
  // Text that listeners (and callbacks of timers) failed with.
  uint32_t errors() const;
  void take_error(String* message);
  // The wrapper of a node (made on first use).
  script::JsObject* wrap(dom::Node* node);
  // The node a wrapper stands for, or nullptr.
  static dom::Node* unwrap(const script::Value& value);

 // (the state of one page's bindings: see DomBindingsInternal.hpp)
  struct Impl;

 private:
  script::Vm& vm_;
  Impl* impl_;
};

// Sets (or, for "", removes) one property of the style attribute of an element, as element.style.setProperty() does. False if memory ran out.
[[nodiscard]] bool write_inline_style(allocators::IAllocator& allocator, dom::Node* element, StringView css_name, StringView value, StringView priority = StringView());

}  // namespace browser
