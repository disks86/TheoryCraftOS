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

#include "Browser/Page.hpp"
#include "Browser/DrawingParts.hpp"
#include "Browser/CacheStore.hpp"
#include "Browser/ServiceWorker.hpp"
#include "Browser/ServiceWorkerPrelude.hpp"
#include "Layout/BoxBuilder.hpp"
#include "Layout/FontMeasurer.hpp"
#include "Layout/Layout.hpp"
#include "Layout/Table.hpp"
#include "Paint/ControlText.hpp"
#include "Paint/PaintBuilder.hpp"
#include "Paint/Raster.hpp"
#include "Browser/ResourceScan.hpp"
#include "Browser/Url.hpp"
#include "Browser/WasmBindings.hpp"
#include "Browser/WebPrelude.hpp"
#include "Script/TypedArray.hpp"
#include "Utility/ByteText.hpp"
#include "Dom/Form.hpp"
#include "Dom/HtmlBuilder.hpp"
#include "Browser/Objects.hpp"
#include "Utility/Move.hpp"

namespace browser {

// What a page in a frame asks of the browser: what it can have it asks the page around it for; going somewhere moves the frame.
class Page::FrameEnv final : public IPageEnvironment {
 public:
  FrameEnv(Page& owner, uint32_t serial) : owner_(owner), serial_(serial) {}
  bool fetch_text(StringView address, uint64_t limit, String* text) override { return owner_.env_.fetch_text(address, limit, text); }
  bool fetch_bytes(StringView address, uint64_t limit, ByteBuffer* out) override { return owner_.env_.fetch_bytes(address, limit, out); }
  // (the request names the frame's page: its origin decides, not that of the page around it)
  bool fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) override { return owner_.env_.fetch_element(request, out, cors_same_origin); }
  bool fetch_script(const ElementFetch& request, String* text, bool* cors_same_origin) override { return owner_.env_.fetch_script(request, text, cors_same_origin); }
  UniquePointer<IVideoClip> open_video(UniquePointer<ByteBuffer> data) override { return owner_.env_.open_video(util::move(data)); }
  UniquePointer<IVideoClip> open_audio(UniquePointer<ByteBuffer> data) override { return owner_.env_.open_audio(util::move(data)); }
  UniquePointer<media::IByteSource> open_source(StringView address) override { return owner_.env_.open_source(address); }
  UniquePointer<IVideoClip> open_video_source(UniquePointer<media::IByteSource> source) override { return owner_.env_.open_video_source(util::move(source)); }
  UniquePointer<IVideoClip> open_audio_source(UniquePointer<media::IByteSource> source) override { return owner_.env_.open_audio_source(util::move(source)); }
  void navigate(StringView address, bool) override { owner_.frame_navigate(serial_, address); }
  void navigate_post(StringView address, StringView type, StringView body) override { owner_.frame_post(serial_, address, type, body); }
  bool clipboard_get(String* text) override { return owner_.env_.clipboard_get(text); }
  void clipboard_set(StringView text) override { owner_.env_.clipboard_set(text); }
  void pick_file(uint32_t node_serial, bool multiple) override { owner_.frame_pick_file(serial_, node_serial, multiple); }
  bool open_window(StringView address, StringView target, bool noopener) override { return owner_.env_.open_window(address, target, noopener); }
  bool open_window_post(StringView address, StringView target, StringView type, StringView body, bool noopener) override { return owner_.env_.open_window_post(address, target, type, body, noopener); }
  void set_hash(StringView) override {}
  void reload() override {}
  void history_go(int32_t) override {}
  uint32_t history_length() override { return 1; }
  void push_state(StringView, StringView, bool, bool) override {}
  void alert(StringView text) override { owner_.env_.alert(text); }
  bool confirm(StringView text) override { return owner_.env_.confirm(text); }
  void scroll_to(int32_t, int32_t) override {}   // (the page around it looks at take_scroll_request() when it draws)
  // A frame can go fullscreen when its <iframe> allows it: the <iframe> is then the fullscreen element of the page around it.
  bool fullscreen_supported() override { return owner_.env_.fullscreen_supported() && owner_.frame_allows_fullscreen(serial_); }
  bool set_fullscreen(bool on) override {
    if (on) {
      const bool ok = owner_.fullscreen_request(owner_.doc_.by_serial(serial_));
      if (ok) owner_.fire_fullscreen_change(owner_.doc_.by_serial(serial_));
      return ok;
    }
    dom::Node* frame = owner_.doc_.by_serial(serial_);
    if (frame && owner_.fullscreen_element() == frame) {
      owner_.fullscreen_exit();
      owner_.fire_fullscreen_change(frame);
    }
    return true;
  }
  uint64_t now_ms() override { return owner_.env_.now_ms(); }
  void console(int level, StringView text) override { owner_.env_.console(level, text); }
  ServiceWorkerHub* service_workers() override { return owner_.env_.service_workers(); }
  CacheStore* cache_store() override { return &owner_.cache_store(); }
  StorageHub& local_storage_hub() override { return owner_.env_.local_storage_hub(); }
  StorageHub& session_storage_hub() override { return owner_.env_.session_storage_hub(); }
  PageHub& page_hub() override { return owner_.env_.page_hub(); }
  uint64_t tab_id() override { return owner_.env_.tab_id(); }
  CookieJar& cookies() override { return owner_.env_.cookies(); }
  bool http_request(const FetchOptions& options, NetResponse* response) override { return owner_.env_.http_request(options, response); }
  void http_answered(const NetResponse& response) override { owner_.env_.http_answered(response); }

 private:
  Page& owner_;
  uint32_t serial_;
};

struct Page::Frame {
  Frame(Page& owner, uint32_t node_serial, allocators::IAllocator& a) : serial(node_serial), key(a), post_type(a), post_body(a), doc(a), env(owner, node_serial), tags(a) {}
  uint32_t serial;
  String key;
  bool reload = false;               // the frame was pointed somewhere again (also to the address it has)
  bool post = false;                 // ... with a POST: post_type / post_body are the request
  String post_type, post_body;
  HtmlDocument doc;
  FrameEnv env;
  UniquePointer<Page> page;
  // What was drawn of it last: `doc` or `picture`.
  enum class Drawn : uint8_t { Nothing, Text, Picture } drawn = Drawn::Nothing;
  UniquePointer<PagePicture> picture;
  int32_t width = 0, height = 0;     // its content box, as the page around it was laid out last
  bool shown = true;                 // that has a box for it
  bool waiting = false;              // loading="lazy": what it names is not loaded yet (there is an empty page, or the one from before)
  bool due = false;                  // ... but is to be now
  bool placed = false, fixed = false;   // `place` is known; it is a place in the window, not on the page
  paint::Affine place;               // from a place in the frame to one on the page around it
  // As far as the page in it goes, at most.
  paint::ScrollOffset reach(paint::ScrollOffset to) const {
    const int32_t most_x = picture && picture->width() > width ? picture->width() - width : 0, most_y = picture && picture->height() > height ? picture->height() - height : 0;
    const int32_t least = picture ? picture->left() : 0;
    return {to.x > most_x ? most_x : to.x < least ? least : to.x, to.y > most_y ? most_y : to.y};
  }
  List<uint16_t> tags;               // for the tag of a serial in it: what that is in the page around it (0: it was never given one)
};

Page::Page(allocators::IAllocator& allocator, IPageEnvironment& environment, StringView address, const MediaEnvironment& media, bool scripts)
    : allocator_(allocator),
      env_(environment),
      scripts_enabled_(scripts),
      media_(media),
      rendered_media_(media),
      address_(allocator),
      log_(allocator),
      first_error_(allocator),
      title_text_(allocator),
      written_(allocator),
      shape_link_(SharedPointer<ShapeLink>::make(allocator, ShapeLink{this})),
      own_doc_(SharedPointer<dom::Document>::make(allocator, allocator)),
      no_doc_(allocator),
      doc_(own_doc_ ? *own_doc_ : no_doc_),
      extra_documents_(allocator),
      scripts_(allocator), deferred_(allocator),
      sheets_(allocator),
      objects_(allocator),
      picker_(allocator),
      frames_(allocator),
      frame_tags_(allocator),
      font_parts_(allocator),
      detached_frames_(allocator),
      messages_(allocator),
      port_homes_(allocator),
      frame_windows_(allocator),
      storage_origin_(allocator),
      state_json_(allocator),
      referrer_(allocator),
      fullscreen_stack_(allocator),
      focus_value_(allocator),
      invalid_text_(allocator),
      style_cache_(allocator),
      canvas_wanted_(allocator),
      web_fonts_(allocator),
      sockets_(allocator),
      rtc_ids_(allocator),
      rtc_sources_(allocator),
      workers_(allocator),
      computed_cache_(allocator),
      geometry_(allocator),
      places_(allocator), inline_pieces_(allocator), text_pieces_(allocator), text_first_(allocator), hit_map_(allocator),
      scroll_offsets_(allocator),
      scroll_areas_(allocator), kept_(allocator),
      scrolled_(allocator) {
  objects_.set_part_pictures(&part_pictures_);
  objects_.set_styles(this);
  address_.assign(address);
  objects_.set_canvas_fonts(this);
  style_cache_media_ = media;
  hub_id_ = env_.page_hub().add_page();
  hub_seen_ = env_.page_hub().serial();
  if (ServiceWorkerHub* hub = env_.service_workers()) {
    sw_client_ = hub->client_add(address);
    if (sw_client_ != 0) next_port_ = ServiceWorkerHub::base_port(false, sw_client_);
  }
}

Page::~Page() {
  if (shape_link_) shape_link_->page = nullptr;
  if (rtc_ids_.count() > 0 || rtc_sources_.count() > 0)   // (the environment is asked only if this page used it: it may have lost its network by now)
    if (IRtcService* rtc = env_.rtc_service()) {
      String ignored(allocator_);
      for (const uint32_t handle : rtc_sources_) rtc->op(0, "source_close", StringView(), StringView(), ConstByteView(), handle, 0, &ignored);
      for (const uint32_t id : rtc_ids_) rtc->release(id);
    }
  if (sw_client_ != 0)
    if (ServiceWorkerHub* hub = env_.service_workers()) hub->client_remove(sw_client_);
  bindings_.reset();
  engine_.reset();
}

bool Page::start_engine() {
  if (engine_) return true;
  if (!scripts_enabled_ || engine_failed_) return false;
  engine_ = UniquePointer<script::Engine>::make(allocator_, allocator_, static_cast<script::IHost*>(this));
  if (engine_ && engine_->ok()) {
    engine_->set_limits(instruction_limit_, memory_limit_);
    bindings_ = UniquePointer<DomBindings>::make(allocator_, engine_->vm(), doc_, static_cast<IDomHost&>(*this));
    if (bindings_ && bindings_->install()) {
      String prelude_error(allocator_);
      if (!engine_->run_library(web_prelude(), &prelude_error)) {   // (fetch, XMLHttpRequest, URLSearchParams ... : the page still works without them)
        prelude_error.insert(0, "The web platform script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!engine_->run_library(dom_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The DOM script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!engine_->run_library(web_assembly_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The WebAssembly script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!engine_->run_library(module_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The module script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!worker_runtime_ && !engine_->run_library(webgl_prelude(), &prelude_error)) {   // (a worker draws nothing: it does without the drawing interfaces)
        prelude_error.insert(0, "The WebGL script failed: ");
        env_.console(3, prelude_error.view());
      }
      bindings_->own_key_listeners();
      prelude_error.clear();
      if (!worker_runtime_ && !engine_->run_library(webgpu_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The WebGPU script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (parent_) {   // a window in a frame starts with the name of the <iframe>
        StringView frame_name;
        if (dom::Node* iframe = parent_->doc_.by_serial(frame_serial_))
          if (dom::get_attribute(iframe, "name", &frame_name) && !frame_name.empty()) {
            const DomBindings::HookArg args[1] = {DomBindings::HookArg::of(frame_name)};
            bindings_->call_hook("__set_window_name", args, 1);
          }
      }
      if (!engine_->run_library(cache_prelude(), &prelude_error) || !engine_->run_library(service_worker_client_prelude(), &prelude_error) ||
          (sw_worker_ != 0 && !engine_->run_library(service_worker_scope_prelude(), &prelude_error))) {
        prelude_error.insert(0, "The service worker script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!worker_runtime_ && !engine_->run_library(animation_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The animation script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!worker_runtime_ && !engine_->run_library(web_audio_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The Web Audio script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!worker_runtime_ && !engine_->run_library(svg_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The SVG script failed: ");
        env_.console(3, prelude_error.view());
      }
      prelude_error.clear();
      if (!engine_->run_library(finish_prelude(), &prelude_error)) {
        prelude_error.insert(0, "The interface script failed: ");
        env_.console(3, prelude_error.view());
      }
      bindings_->mark_interfaces();
      if (worker_runtime_) {   // (last: what came before was written for a window, and this takes the window away)
        prelude_error.clear();
        if (!engine_->run_library(worker_prelude(), &prelude_error)) {
          prelude_error.insert(0, "The worker script failed: ");
          env_.console(3, prelude_error.view());
        }
      }
      bindings_->set_ready_state(loading_ ? "loading" : "complete");
      bindings_->set_hidden(hidden_);
      if (hidden_probe_) engine_->vm().define_native(engine_->vm().global(), "hiddenOf", hidden_of, 1);
      engine_->vm().settle();   // (more than half of what the preludes allocate is garbage by now)
      return true;
    }
  }
  bindings_.reset();
  engine_.reset();
  engine_failed_ = true;
  return false;
}

void Page::note_error(StringView text) {
  if (errors_++ == 0) first_error_.assign(text);
  if (log_.size() < 16 * 1024) {
    log_.append("script error: ");
    log_.append(text);
    log_.push_back('\n');
  }
}

StringView Page::base_address() {
  const StringView own = outer_base_.empty() ? address_.view() : outer_base_.view();
  if (!doc_.has_base) return own;
  if (base_version_ != doc_.version()) {
    base_version_ = doc_.version();
    base_.clear();
    for (const dom::Node* n = doc_.root(); n; n = dom::next_in_tree(n, doc_.root())) {
      StringView href;
      if (!n->is_tag("base") || !dom::get_attribute(n, "href", &href)) continue;
      String absolute(allocator_);
      if (resolve_reference(allocator_, own, href, &absolute)) base_.assign(absolute.view());   // (data: and javascript: are none, and then there is no other)
      break;
    }
  }
  return base_.empty() ? own : base_.view();
}

bool Page::resolve(StringView reference, String* out) { return resolve_reference(allocator_, base_address(), reference, out); }

// What the pictures and videos of the page fetch through: the page's environment, with the service worker in charge of the page asked first.
class PageObjectEnv final : public IObjectEnvironment {
 public:
  explicit PageObjectEnv(Page& page) : page_(page) {}
  bool fetch_bytes(StringView address, uint64_t limit, ByteBuffer* out) override { return page_.sw_fetch_bytes(address, "image", limit, out); }
  bool fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) override { return page_.fetch_element(request, out, cors_same_origin); }
  // A file read while it plays is that very address (IPageLoader::open_source follows no redirect): it is CORS-same-origin if the address is of the page's
  // origin. One of another origin asked for with crossorigin is fetched whole instead, so that its answer can be checked.
  UniquePointer<media::IByteSource> open_element_source(const ElementFetch& request, bool* cors_same_origin) override {
    *cors_same_origin = page_.same_origin_as_page(request.address);
    if (request.cors != CorsSetting::None && !*cors_same_origin) return UniquePointer<media::IByteSource>();
    return page_.environment().open_source(request.address);
  }
  UniquePointer<IVideoClip> open_video(UniquePointer<ByteBuffer> data) override { return page_.environment().open_video(util::move(data)); }
  UniquePointer<IVideoClip> open_audio(UniquePointer<ByteBuffer> data) override { return page_.environment().open_audio(util::move(data)); }
  UniquePointer<media::IByteSource> open_source(StringView address) override { return page_.environment().open_source(address); }
  UniquePointer<IVideoClip> open_video_source(UniquePointer<media::IByteSource> source) override { return page_.environment().open_video_source(util::move(source)); }
  UniquePointer<IVideoClip> open_audio_source(UniquePointer<media::IByteSource> source) override { return page_.environment().open_audio_source(util::move(source)); }
  bool video_decode_accelerated(StringView codec, uint32_t width, uint32_t height) override { return page_.environment().video_decode_accelerated(codec, width, height); }

 private:
  Page& page_;
};

IObjectEnvironment& Page::object_environment() {
  if (!object_env_) object_env_ = UniquePointer<PageObjectEnv>::make(allocator_, *this);
  return object_env_ ? static_cast<IObjectEnvironment&>(*object_env_) : static_cast<IObjectEnvironment&>(env_);
}

// --- Service workers and the Cache API ---------------------------------------------------------------------------------------

void Page::set_service_worker(ServiceWorkerHub* hub, uint32_t worker) {
  sw_hub_ = hub;
  sw_worker_ = worker;
  next_port_ = ServiceWorkerHub::base_port(true, worker);
}

CacheStore& Page::cache_store() {
  if (CacheStore* shared = env_.cache_store()) return *shared;
  if (!own_caches_) own_caches_ = UniquePointer<CacheStore>::make(allocator_, allocator_);
  return *own_caches_;
}

// The answer for a request of this document, from the service worker in charge of it if there is one; Pass when nobody answered.
bool Page::http_request(const FetchOptions& options, NetResponse* response) {
  if (sw_client_ != 0 && !options.skip_service_worker) {
    if (ServiceWorkerHub* hub = env_.service_workers()) {
      switch (hub->intercept(sw_client_, options, StringView(), false, response)) {
        case ServiceWorkerHub::Intercept::Responded: return true;
        case ServiceWorkerHub::Intercept::Failed: return false;
        case ServiceWorkerHub::Intercept::Pass: break;
      }
    }
  }
  return env_.http_request(options, response);
}

bool Page::sw_fetch_bytes(StringView address, StringView destination, uint64_t limit, ByteBuffer* out) {
  if (sw_client_ != 0 && (address.starts_with("http://") || address.starts_with("https://"))) {
    if (ServiceWorkerHub* hub = env_.service_workers()) {
      FetchOptions options;
      options.url = address;
      options.mode = FetchOptions::Mode::NoCors;
      options.page_address = address_.view();
      options.now_ms = env_.now_ms();
      NetResponse response(allocator_);
      switch (hub->intercept(sw_client_, options, destination, false, &response)) {
        case ServiceWorkerHub::Intercept::Responded:
          return response.status < 400 && response.body.size() <= limit && out->append(response.body.view());
        case ServiceWorkerHub::Intercept::Failed: return false;
        case ServiceWorkerHub::Intercept::Pass: break;
      }
    }
  }
  return env_.fetch_bytes(address, limit, out);
}

bool IPageEnvironment::fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) {
  *cors_same_origin = false;
  if (request.cors == CorsSetting::None) return fetch_bytes(request.address, request.limit, out);
  allocators::IAllocator& allocator = out->allocator();
  String origin(allocator);
  page_origin_of(allocator, request.page_address, &origin);
  FetchOptions options;
  element_fetch_options(request, origin.view(), &options);
  options.now_ms = now_ms();
  NetResponse response(allocator);
  if (!http_request(options, &response) || response.status >= 400 || response.body.size() > request.limit) [[unlikely]] return false;
  *cors_same_origin = element_answer_clean(response);
  return out->append(response.body.view());
}

bool IPageEnvironment::fetch_script(const ElementFetch& request, String* text, bool* cors_same_origin) {
  *cors_same_origin = false;
  if (!fetch_text(request.address, request.limit, text)) [[unlikely]] return false;
  *cors_same_origin = same_origin_address(text->allocator(), request.page_address, request.address);
  return true;
}

bool Page::same_origin_as_page(StringView address) { return same_origin_address(allocator_, address_.view(), address); }

bool Page::fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) {
  *cors_same_origin = false;
  ElementFetch mine = request;
  mine.page_address = address_.view();
  if (sw_client_ != 0 && (request.address.starts_with("http://") || request.address.starts_with("https://"))) {
    if (ServiceWorkerHub* hub = env_.service_workers()) {   // (the worker is told the request as the element makes it: no-cors, or CORS with its credentials)
      String origin(allocator_);
      page_origin_of(allocator_, address_.view(), &origin);
      FetchOptions options;
      element_fetch_options(mine, origin.view(), &options);
      if (request.cors == CorsSetting::None) {   // (a worker sees a no-cors request of the page, not the browser's own load)
        options.mode = FetchOptions::Mode::NoCors;
        options.page_address = address_.view();
      }
      options.now_ms = env_.now_ms();
      NetResponse response(allocator_);
      switch (hub->intercept(sw_client_, options, request.destination, false, &response)) {
        case ServiceWorkerHub::Intercept::Responded:
          if (response.status >= 400 || response.body.size() > request.limit) [[unlikely]] return false;
          *cors_same_origin = element_answer_clean(response);
          return out->append(response.body.view());
        case ServiceWorkerHub::Intercept::Failed: return false;
        case ServiceWorkerHub::Intercept::Pass: break;
      }
    }
  }
  return env_.fetch_element(mine, out, cors_same_origin);
}

bool Page::fetch_text_via_sw(StringView address, const char* destination, uint64_t limit, String* text) {
  const uint64_t started = env_.monotonic_us();
  bool ok;
  if (sw_client_ != 0 && env_.service_workers() && env_.service_workers()->client_controller(sw_client_, nullptr) != 0) {
    ByteBuffer bytes(allocator_);
    ok = sw_fetch_bytes(address, destination, limit, &bytes) && text->assign(StringView(bytes.view()));
  } else {
    ok = env_.fetch_text(address, limit, text);
  }
  const uint64_t took = env_.monotonic_us() - started;
  phase_.fetch += took;
  ++phase_.fetch_count;
  phase_.fetch_bytes += text->size();
  if (took > phase_.slowest_fetch) {
    phase_.slowest_fetch = took;
    slowest_fetch_url_.assign(address);
  }
  return ok;
}

bool Page::fetch_script_text(StringView address, String* text, bool* cors_same_origin) {
  *cors_same_origin = false;
  if (address.starts_with("data:")) {   // (a data: script is the page's own, whatever is in it)
    *cors_same_origin = true;
    return fetch_text_via_sw(address, "script", kMaxScriptBytes, text);
  }
  const uint64_t started = env_.monotonic_us();
  bool ok = false, answered = false;
  if (sw_client_ != 0 && (address.starts_with("http://") || address.starts_with("https://"))) {
    if (ServiceWorkerHub* hub = env_.service_workers()) {   // (the worker answers the no-cors request the element makes: an opaque answer mutes the script)
      FetchOptions options;
      options.url = address;
      options.mode = FetchOptions::Mode::NoCors;
      options.page_address = address_.view();
      options.now_ms = env_.now_ms();
      NetResponse response(allocator_);
      switch (hub->intercept(sw_client_, options, "script", false, &response)) {
        case ServiceWorkerHub::Intercept::Responded:
          answered = true;
          ok = response.status < 400 && response.body.size() <= kMaxScriptBytes && text->assign(StringView(response.body.view()));
          *cors_same_origin = ok && element_answer_clean(response);
          break;
        case ServiceWorkerHub::Intercept::Failed: answered = true; break;
        case ServiceWorkerHub::Intercept::Pass: break;
      }
    }
  }
  if (!answered) {
    ElementFetch request;
    request.address = address;
    request.page_address = address_.view();
    request.destination = "script";
    request.limit = kMaxScriptBytes;
    ok = env_.fetch_script(request, text, cors_same_origin);
  }
  if (!ok) *cors_same_origin = false;
  const uint64_t took = env_.monotonic_us() - started;
  phase_.fetch += took;
  ++phase_.fetch_count;
  phase_.fetch_bytes += text->size();
  if (took > phase_.slowest_fetch) {
    phase_.slowest_fetch = took;
    slowest_fetch_url_.assign(address);
  }
  return ok;
}

// The first `limit` bytes of `text` (substr() stops the OS when asked for more than there is).
static StringView head(StringView text, uint64_t limit) {
  return text.substr(0, text.size() < limit ? text.size() : limit);
}

static void append_ms(String* out, uint64_t us) {
  out->append_uint(us / 1000);
  out->append("ms");
}

// One line for the status bar and the console, short numbers first (the status bar cuts it off):
// "load 5200ms [downloads 3100ms/12 files, scripts 1900ms/43, events 1ms]; render 900ms [...]; slowest download ...; slowest script ...".
void Page::timing_summary(String* out) const {
  if (phase_.load == 0 && phase_.render == 0) return;
  out->append("load ");
  append_ms(out, phase_.load);
  out->append(" [downloads ");
  append_ms(out, phase_.fetch);
  out->append("/");
  out->append_uint(phase_.fetch_count);
  out->append(" files ");
  out->append_uint(phase_.fetch_bytes >> 10);
  out->append(" KiB, scripts ");
  append_ms(out, phase_.script);
  out->append("/");
  out->append_uint(phase_.script_count);
  out->append(", events ");
  append_ms(out, phase_.events);
  if (engine_) {
    out->append(", script heap ");
    out->append_uint(engine_->vm().heap_bytes() >> 20);
    out->append(" MiB/");
    out->append_uint(engine_->vm().collections());
    out->append(" collections (");
    out->append_uint(engine_->vm().major_collections());
    out->append(" major)");
  }
  out->append("]; render ");
  append_ms(out, phase_.render);
  out->append(" [style sheets download ");
  append_ms(out, phase_.styles_fetch);
  out->append(", style rules ");
  append_ms(out, phase_.styles);
  out->append("/");
  out->append_uint(style_cache_.rule_count());
  out->append(", boxes ");
  append_ms(out, phase_.boxes);
  out->append(", layout ");
  append_ms(out, phase_.layout);
  out->append(", paint ");
  append_ms(out, phase_.paint);
  out->append(", resize observers ");
  append_ms(out, phase_.observers);
  out->append(", intersection observers ");
  append_ms(out, phase_.intersection);
  out->append(", rest ");
  append_ms(out, phase_.observers_end);
  out->append("]; slowest download ");
  append_ms(out, phase_.slowest_fetch);
  out->append(" ");
  out->append(head(slowest_fetch_url_.view(), 80));
  out->append("; slowest script ");
  append_ms(out, phase_.slowest_script);
  out->append(" ");
  out->append(head(slowest_script_name_.view(), 80));
}

// What the service worker hub has to say to this document, as events of navigator.serviceWorker.
void Page::deliver_sw_events() {
  ServiceWorkerHub* hub = env_.service_workers();
  if (!hub || sw_client_ == 0) return;
  String json(allocator_);
  while (hub->client_take_event(sw_client_, &json)) {
    if (!bindings_) continue;
    using Arg = DomBindings::HookArg;
    const Arg args[1] = {Arg::of(json.view())};
    bindings_->call_hook("__sw_event", args, 1);
    json.clear();
  }
  flush_errors();
}

bool Page::run_worker_script(StringView source, String* error) {
  if (!start_engine()) {
    error->assign("The script engine could not be started.");
    return false;
  }
  String result(allocator_);
  const bool ok = engine_->run(source, error, &result);
  flush_errors();
  return ok;
}

void Page::internal_names(String* out) {
  out->clear();
  if (!engine_) return;
  const script::JsObject* internals = engine_->vm().internals();
  for (uint32_t i = 0; i < internals->prop_count; ++i) {
    if (internals->props[i].key->symbol) continue;
    out->append(internals->props[i].key->view());
    out->append("\n");
  }
}

// hiddenOf(v) for tests (Page::add_hidden_probe): whether `v` is one of the library's hidden keys, which no value a page holds may be (script::Vm::plain).
bool Page::hidden_of(script::Vm& vm, const script::Value& self, const script::Value* args, uint32_t argc, script::Value* result) {
  (void)vm;
  (void)self;
  *result = script::Value::make_bool(argc > 0 && args[0].is_string() && args[0].as_string()->hidden);
  return true;
}

void Page::hidden_key_names(String* out) {
  out->clear();
  if (!engine_) return;
  const script::JsObject* keys = engine_->vm().hidden_keys();
  for (uint32_t i = 0; i < keys->prop_count; ++i) {
    out->append(keys->props[i].key->view());
    out->append("\n");
  }
}

bool Page::call_global(StringView name, const DomBindings::HookArg* args, uint32_t count, String* result) {
  if (!start_engine()) return false;
  const bool ok = bindings_->call_hook(name, args, count, result);
  flush_errors();
  return ok;
}

bool Page::run_timers_ahead(uint32_t max) {
  if (!engine_) return false;
  // Only as far as the last setTimeout: an interval (a poll of cookieStore, a heartbeat) never runs out, and running ahead to it would spin the worker and
  // move its clock hours forward on every event.
  double last;
  if (!engine_->last_one_shot_timer(&last)) return false;
  String error(allocator_);
  engine_->run_timers_until(last, max, &error);
  if (!error.empty()) note_error(error.view());
  flush_errors();
  return true;
}

bool Page::has_timers() {
  double due;
  return engine_ && engine_->next_timer(&due);
}

// --- Loading -----------------------------------------------------------------------------------------------------------------

// Asks the environment to start downloading what the page's HTML names, so the scripts and style sheets arrive while the page is read.
void Page::prefetch_resources(StringView html) {
  if (sw_client_ != 0 && env_.service_workers() && env_.service_workers()->client_controller(sw_client_, nullptr) != 0) return;   // (a service worker may answer these: they are fetched when needed)
  String base(allocator_);
  base.assign(outer_base_.empty() ? address_.view() : outer_base_.view());
  bool based = false;   // (the first <base> counts)
  scan_resources(html, [&](ResourceKind kind, StringView reference) {
    if (kind == ResourceKind::Script && !scripts_enabled_) return;
    String address(allocator_);
    const bool known = resolve_reference(allocator_, base.view(), reference, &address);
    if (kind == ResourceKind::Base) {
      if (known && !based) base.assign(address.view());
      based = true;
      return;
    }
    if (known && (address.view().starts_with("http://") || address.view().starts_with("https://"))) env_.prefetch(address.view());
  });
}

bool Page::load(StringView html) {
  const uint64_t load_started = env_.monotonic_us();
  const bool loaded = load_document(html);
  phase_.load = env_.monotonic_us() - load_started;
  return loaded;
}

bool Page::load_document(StringView html) {
  prefetch_resources(html);
  loading_ = true;
  const bool ok = dom::build_document(doc_, html, scripts_enabled_ ? static_cast<dom::IScriptRunner*>(this) : nullptr);
  loading_ = false;
  if (!ok) return false;
  const uint64_t events_started = env_.monotonic_us();
  if (deferred_.count() > 0) start_engine();
  if (scripts_enabled_ && !engine_) {   // (a page whose only scripts are modules or import maps: the parser left them to the module loader)
    for (dom::Node* n = doc_.root(); n; n = dom::next_in_tree(n, doc_.root())) {
      StringView type;
      if (n->is_tag("script") && dom::get_attribute(n, "type", &type) && (type.equals_ignore_case("module") || type.equals_ignore_case("importmap"))) {
        start_engine();
        break;
      }
    }
  }
  if (scripts_enabled_ && !engine_ && has_inline_scripts()) start_engine();
  if (engine_ && bindings_) {
    bindings_->set_current_script(nullptr);
    bindings_->set_ready_state("interactive");
    EventInit state_change;
    state_change.cancelable = false;
    state_change.bubbles = false;
    bindings_->dispatch(doc_.root(), "readystatechange", state_change);
    run_deferred_scripts();
    bindings_->call_hook("__run_parsed_scripts", nullptr, 0);   // (module scripts run after parsing and before DOMContentLoaded)
    flush_errors();
    EventInit bubbling;
    bubbling.cancelable = false;
    bindings_->dispatch(doc_.root(), "DOMContentLoaded", bubbling);
    load_told_ = true;
    bindings_->set_ready_state("complete");
    EventInit plain;
    plain.cancelable = false;
    plain.bubbles = false;
    bindings_->dispatch(doc_.root(), "readystatechange", plain);
    bindings_->dispatch(nullptr, "load", plain);   // (load is the window's)
    bindings_->call_hook("__fire_pageshow", nullptr, 0);
    // (with fonts of its own to lay text out with, document.fonts is ready after the first picture; if none comes, as for a page nobody looks at, soon)
    const DomBindings::HookArg pending = DomBindings::HookArg::of(layout_fonts_ != nullptr && !fonts_told_ && web_fonts_.list());
    bindings_->call_hook("__font_load_end", &pending, 1);
    if (bindings_->errors()) {
      String text(allocator_);
      bindings_->take_error(&text);
      note_error(text.view());
    }
  }
  phase_.events = env_.monotonic_us() - events_started;
  if (address_.view().find('#') != StringView::npos) fragment_pending_ = true;
  for (dom::Node* n = doc_.root(); n; n = dom::next_in_tree(n, doc_.root())) {   // autofocus
    if (n->is_element() && dom::has_attribute(n, "autofocus") && dom::is_focusable(n)) {
      set_focus(n);
      break;
    }
  }
  return true;
}

// Is there something for scripts to do in a page without a <script>: an onclick attribute (or another handler), a javascript: link?
bool Page::has_inline_scripts() const {
  for (const dom::Node* n = doc_.root(); n; n = dom::next_in_tree(n, doc_.root())) {
    if (!n->is_element()) continue;
    for (const dom::Attribute& a : n->attrs) {
      const StringView name = a.name.view(), value = a.value.view();
      if (name.size() > 4 && name.starts_with("on") && !value.trimmed().empty()) return true;
      if (name.equals("href") && value.starts_with("javascript:")) return true;
    }
  }
  return false;
}

StringView Page::external(uint32_t index, StringView src) {
  if (index >= kMaxExternalScripts) return StringView();
  for (uint64_t i = 0; i < scripts_.count(); ++i)
    if (scripts_[i].serial == index + 1) return scripts_[i].text.view();
  Fetched f(allocator_);
  f.serial = index + 1;
  if (resolve(src, &f.address)) {
    bool clean = false;
    f.ok = fetch_script_text(f.address.view(), &f.text, &clean);
    f.muted = f.ok && !clean;
  }
  if (!scripts_.push_back(util::move(f))) return StringView();
  return scripts_[scripts_.count() - 1].text.view();
}

// A <script src crossorigin> is fetched with a CORS request (credentials as the attribute says); a server of another origin that does not allow the page
// gets the script refused: it does not run, and the element gets an error event. Without the attribute it is fetched as any script (external()).
StringView Page::external_script(dom::Node* script, uint32_t index, StringView src) {
  const CorsSetting cors = cors_setting_of(script);
  if (cors == CorsSetting::None || index >= kMaxExternalScripts) return external(index, src);
  for (uint64_t i = 0; i < scripts_.count(); ++i)
    if (scripts_[i].serial == index + 1) return scripts_[i].text.view();
  Fetched f(allocator_);
  f.serial = index + 1;
  if (resolve(src, &f.address)) {
    ElementFetch request;
    request.address = f.address.view();
    request.cors = cors;
    request.destination = "script";
    request.limit = kMaxScriptBytes;
    ByteBuffer body(allocator_);
    bool clean = false;
    if (f.address.view().starts_with("data:")) {   // (a data: script is the page's own: no request leaves the page)
      String type(allocator_);
      f.ok = decode_data_url(allocator_, f.address.view(), &type, &body);
    } else {
      f.ok = fetch_element(request, &body, &clean);
    }
    if (f.ok && !f.text.assign(StringView(body.view()))) [[unlikely]] f.ok = false;
    if (!f.ok) f.text.clear();
  }
  if (!scripts_.push_back(util::move(f))) return StringView();
  return scripts_[scripts_.count() - 1].text.view();
}

void Page::external_done(dom::Node* script, uint32_t index) {
  bool ok = false;
  for (const Fetched& f : scripts_.view()) ok = ok || (f.serial == index + 1 && f.ok);
  if (bindings_) fire(script, ok ? "load" : "error", false);
}

bool Page::defer(dom::Node* script, uint32_t index) { return index < kMaxExternalScripts && deferred_.push_back(Deferred{script->serial, index}); }

// In the order of the page, before DOMContentLoaded.
void Page::run_deferred_scripts() {
  String written(allocator_);
  for (uint64_t i = 0; i < deferred_.count(); ++i) {
    dom::Node* script = doc_.by_serial(deferred_[i].script);
    StringView src;
    if (!script || !dom::get_attribute(script, "src", &src)) continue;
    const StringView source = external_script(script, deferred_[i].index, src);
    if (!source.empty()) {
      running_deferred_ = true;
      run(script, source, &written);
      running_deferred_ = false;
    }
    external_done(script, deferred_[i].index);
  }
  deferred_.clear();
}

void Page::run(dom::Node* script, StringView source, String* written) { run_placed(script, source, written, script::SourceOrigin()); }

// (an inline script of the document: its lines, and the columns of its first line, count from the document's)
void Page::run_inline(dom::Node* script, StringView source, String* written, uint32_t line, uint32_t column) {
  run_placed(script, source, written, script::SourceOrigin{line, column});
}

void Page::run_placed(dom::Node* script, StringView source, String* written, script::SourceOrigin origin) {
  if (!start_engine()) return;
  bindings_->set_current_script(script);
  written_.clear();
  String error(allocator_);
  const uint64_t started = env_.monotonic_us();
  // the script's address (an inline one is the page's), and whether its errors are muted: a script of another origin that was not CORS-same-origin
  StringView url = address_.view();
  bool muted = false;
  for (const Fetched& f : scripts_.view()) {
    if (f.text.view().data() != source.data() || source.empty()) continue;
    url = f.address.view();
    muted = f.muted;
    break;
  }
  if (!engine_->run(source, &error, nullptr, engine_->vm().add_script(url, muted), origin)) script_error(error.view());   // (a syntax error too: HTML reports it at the window)
  const uint64_t took = env_.monotonic_us() - started;
  phase_.script += took;
  ++phase_.script_count;
  if (took > phase_.slowest_script) {
    phase_.slowest_script = took;
    StringView src;
    slowest_script_name_.clear();
    if (script && dom::get_attribute(script, "src", &src)) slowest_script_name_.assign(src);
    else {
      slowest_script_name_.append("inline, ");
      slowest_script_name_.append_uint(source.size() >> 10);
      slowest_script_name_.append(" KiB");
    }
  }
  if (bindings_->errors()) {
    String text(allocator_);
    bindings_->take_error(&text);
    note_error(text.view());
  }
  written->append(written_.view());
  written_.clear();
  bindings_->set_current_script(nullptr);
}

void Page::document_write(StringView text, bool newline) {
  written_.append(text);
  if (newline) written_.push_back('\n');
}

void Page::console(int level, StringView text) {
  if (log_.size() < 16 * 1024) {
    if (level == 2) log_.append("warning: ");
    if (level == 3) log_.append("error: ");
    log_.append(text);
    log_.push_back('\n');
  }
  env_.console(level, text);
}

StringView Page::page_title() {
  document_title(doc_, &title_text_);
  return title_text_.view();
}

void Page::set_title(StringView title) {
  dom::Node* t = nullptr;
  for (dom::Node* n = doc_.root(); n && !t; n = dom::next_in_tree(n, doc_.root()))
    if (n->is_tag("title")) t = n;
  if (!t && doc_.head()) {
    t = doc_.create_element("title");
    if (t) dom::append_child(doc_.head(), t);
  }
  if (t) dom::set_text_content(t, title);
}

// --- Styles -------------------------------------------------------------------------------------------------------------------

StringView Page::linked(const dom::Node* link_element) {
  for (uint64_t i = 0; i < sheets_.count(); ++i)
    if (sheets_[i].serial == link_element->serial) return sheets_[i].text.view();
  return StringView();
}

bool Page::fetched_already(const dom::Node* link) const {
  for (uint64_t i = 0; i < sheets_.count(); ++i)
    if (sheets_[i].serial == link->serial) return true;
  return false;
}

// Fetches the sheets that <link rel=stylesheet> elements name and that were not fetched yet (the ones scripts added too).
// The href of a <link rel=stylesheet> element that was not fetched yet (false for any other node).
bool Page::pending_style_link(const dom::Node* n, StringView* href) const {
  StringView rel;
  if (!n->is_tag("link") || !dom::get_attribute(n, "rel", &rel) || !dom::get_attribute(n, "href", href) || href->empty()) return false;
  bool stylesheet = false;
  uint64_t i = 0;
  while (i < rel.size()) {
    while (i < rel.size() && rel[i] == ' ') ++i;
    const uint64_t start = i;
    while (i < rel.size() && rel[i] != ' ') ++i;
    if (rel.substr(start, i - start).equals_ignore_case("stylesheet")) stylesheet = true;
  }
  return stylesheet && !fetched_already(n);
}

void Page::fetch_pending_styles() {
  // First ask for every sheet (they download side by side), then collect them in order.
  uint64_t requested = sheets_.count();
  for (const dom::Node* n = doc_.root(); n && requested < kMaxStyleSheets; n = dom::next_in_tree(n, doc_.root())) {
    StringView href;
    String address(allocator_);
    if (!pending_style_link(n, &href)) continue;
    ++requested;
    if (resolve(href, &address)) env_.prefetch(address.view());
  }
  for (const dom::Node* n = doc_.root(); n; n = dom::next_in_tree(n, doc_.root())) {
    StringView href;
    if (sheets_.count() >= kMaxStyleSheets || !pending_style_link(n, &href)) continue;
    Fetched f(allocator_);
    f.serial = n->serial;
    String text(allocator_);
    if (resolve(href, &f.address)) {
      // (<link crossorigin>: a CORS request, whose sheet is not applied when the server of another origin does not allow the page)
      const CorsSetting cors = cors_setting_of(n);
      if (cors == CorsSetting::None || f.address.view().starts_with("data:")) {
        f.ok = fetch_text_via_sw(f.address.view(), "style", kMaxStyleSheetBytes, &text);
      } else {
        ElementFetch request;
        request.address = f.address.view();
        request.cors = cors;
        request.destination = "style";
        request.limit = kMaxStyleSheetBytes;
        ByteBuffer body(allocator_);
        bool clean = false;
        f.ok = fetch_element(request, &body, &clean) && text.assign(StringView(body.view()));
      }
      if (f.ok && !rebase_css_urls(allocator_, text.view(), f.address.view(), &f.text)) [[unlikely]] note_error("Out of memory reading a style sheet");
    }
    objects_.queue_event(n->serial, f.ok ? "load" : "error");   // (fired with the objects' events, as a task: styles are being worked out now)
    sheets_.push_back(util::move(f));   // (even an empty answer: it is not asked for again)
  }
}

const StyleSheet& Page::style_sheet() {
  if (!style_cache_valid_ || style_cache_version_ != doc_.version() || style_cache_media_ != media_) {
    fetch_pending_styles();   // (a script that asks for a style or a size waits for the sheets, as in a browser; and rules kept without them would stay)
    RenderOptions options;
    options.media = media_;
    options.styles = this;
    // the element shown fullscreen covers the viewport (read first: the page's own rules, apart from !important ones, win)
    static const char kFullscreenCss[] =
        ":fullscreen { background-color: #000; color: #fff; }"
        ":fullscreen { position: fixed !important; top: 0 !important; left: 0 !important; right: 0 !important; bottom: 0 !important; width: 100% !important;"
        " height: 100% !important; max-width: none !important; max-height: none !important; margin: 0 !important; box-sizing: border-box !important; z-index: 2147483647 !important; }";
    if (!fullscreen_stack_.empty()) options.extra_css = StringView(kFullscreenCss);
    // Scripts change the page all the time, and the style sheets almost never: when the <style> and <link> elements are as they were, so are the rules (the page
    // changing is no reason to read megabytes of CSS again), and the computed styles kept for scripts stay until a change under them (computed_style).
    const uint64_t sources = style_sources_fingerprint(doc_, options);
    if (!(style_cache_valid_ && style_cache_media_ == media_ && sources == style_sources_)) {
      computed_cache_.clear();
      style_cache_.clear();
      ++style_generation_;
      collect_style_sheets(doc_, options, &style_cache_);
      canvas_wanted_.clear();
      if (!web_fonts_.declare(style_cache_, base_address())) [[unlikely]] note_error("Out of memory reading the page's @font-face rules");
      style_sources_ = sources;
    }
    style_cache_.set_container_sizes(this);
    style_cache_version_ = doc_.version();
    style_cache_media_ = media_;
    style_cache_valid_ = true;
  }
  if (style_cache_.derived_nearly_full()) {   // (the text the derived styles point to is let go: the kept ones go with it)
    computed_cache_.clear();
    style_cache_.reset_derived();
    ++style_generation_;
  }
  return style_cache_;
}

// Before the styles of the whole document are worked out (boxes for a picture or for the geometry): the text and custom property scopes the derived styles
// point to are let go when they are near their limit, so that they do not grow without end with every picture. (Not every time: the computed styles kept for
// scripts point into them too and would go with them.)
void Page::start_whole_styles() {
  style_sheet();
  if (!style_cache_.derived_nearly_full(true)) return;
  computed_cache_.clear();
  style_cache_.reset_derived();
  ++style_generation_;
}

Style derive_style(const Style& parent, const dom::Node* n, const StyleSheet& sheet);   // Renderer.cpp

// The container of an element: the nearest ancestor with container-type (named `name` when given). Its width and height are the lengths its style gives (the
// viewport where it has none: the page layout does not report box sizes back to the style).
bool Page::container_size(const dom::Node* element, StringView name, int32_t* width_px, int32_t* height_px) {
  for (const dom::Node* a = element ? element->parent : nullptr; a && a->is_element(); a = a->parent) {
    Style s;
    if (!computed_style(a, &s) || s.container_type == 0) continue;
    if (!name.empty()) {
      bool named = false;
      const StringView names = style_cache_.text(s.container_name);
      uint64_t at = 0;
      while (at < names.size()) {
        while (at < names.size() && names[at] == ' ') ++at;
        const uint64_t start = at;
        while (at < names.size() && names[at] != ' ') ++at;
        if (at > start && names.substr(start, at - start).equals(name)) named = true;
      }
      if (!named) continue;
    }
    if (s.width.kind == Length::Px && !s.width.has_percent()) *width_px = s.width.px100 / 100;
    if (s.height.kind == Length::Px && !s.height.has_percent()) *height_px = s.height.px100 / 100;
    return true;
  }
  return false;
}

bool Page::computed_pseudo_style(const dom::Node* element, PseudoElement pseudo, Style* out) {
  Style parent;
  if (!computed_style(element, &parent)) return false;
  Style s = parent.inherit();
  if (style_sheet().has_pseudo(element, pseudo)) style_sheet().apply(element, StringView(), parent, &s, pseudo);
  *out = s;
  return true;
}

bool Page::computed_style(const dom::Node* element, Style* out) {
  // the same chain the box builder walks, table presentation (td, tr, cellpadding ...) included
  const dom::Node* chain[512];
  uint32_t depth = 0;
  for (const dom::Node* n = element; n && n->is_element() && depth < 512; n = n->parent) chain[depth++] = n;
  const StyleSheet& sheet = style_sheet();
  if (computed_cache_focus_ != focus_ || computed_cache_.count() > kMaxComputedStyles) {
    computed_cache_.clear();
    computed_cache_focus_ = focus_;
  }
  // Which kept styles are still good: the latest change on the way up from each element of the chain (through the nodes above the chain too: the document,
  // a shadow root and its host), compared with when the style was worked out. With :has() any change anywhere may matter.
  const bool siblings = sheet.uses_siblings();
  uint64_t above = 0;   // the latest change above chain[depth - 1]
  const dom::Node* top = depth ? chain[depth - 1] : element;
  for (const dom::Node* n = depth ? chain[depth - 1]->parent : nullptr; n;) {
    above = above > n->style_stamp ? above : n->style_stamp;
    top = n;
    if (n->parent) n = n->parent;
    else n = n->shadow_host;
  }
  if (depth && siblings && chain[depth - 1]->parent && chain[depth - 1]->parent->child_attribute_stamp > above) above = chain[depth - 1]->parent->child_attribute_stamp;
  uint64_t latest[512];   // latest[i]: the latest change at chain[i] or above
  for (uint32_t i = depth; i > 0; --i) {
    const dom::Node* n = chain[i - 1];
    uint64_t t = i < depth ? latest[i] : above;
    if (n->style_stamp > t) t = n->style_stamp;
    if (siblings && i < depth && chain[i]->child_attribute_stamp > t) t = chain[i]->child_attribute_stamp;
    latest[i - 1] = t;
  }
  const uint64_t epoch = doc_.style_epoch() + (sheet.uses_has() ? doc_.style_clock() << 20 : 0);
  Style s;
  uint32_t known = depth;   // chain[known..depth) is above the nearest ancestor whose style is kept: s starts as that one's
  for (uint32_t i = 0; i < depth; ++i) {
    if (const ComputedEntry* hit = computed_cache_.find(chain[i])) {
      if (hit->epoch != epoch || hit->top != top || hit->stamp < latest[i]) continue;   // (stale: worked out again below, and replaced)
      s = hit->style;
      known = i;
      break;
    }
  }
  if (known == 0) {
    *out = s;
    return true;
  }
  for (uint32_t i = known; i > 0; --i) {
    const dom::Node* n = chain[i - 1];
    const Style parent = s;
    s = derive_style(parent, n, sheet);
    if (s.display != Display::None) layout::apply_table_presentation(n, parent, sheet, &s);
    // computed values that depend on the neighbours: an absolutely positioned box does not float, and a flex or grid item is blockified
    if (s.position == Position::Absolute || s.position == Position::Fixed) s.float_side = Float::None;
    if ((parent.layout == Layout::Flex || parent.layout == Layout::Grid) && parent.display != Display::None && s.display == Display::Inline && !s.contents) {
      s.display = Display::Block;
      s.inline_box = false;
    }
    if (s.own_background) {
      s.background = s.own_background_color;
      s.background_block = s.display != Display::Inline;
    }
    ComputedEntry entry;
    entry.style = s;
    entry.stamp = doc_.style_clock();
    entry.epoch = epoch;
    entry.top = top;
    computed_cache_.put(n, entry);
  }
  *out = s;
  return true;
}

bool Page::render(HtmlDocument* out) {
  prune_fullscreen();
  fetch_pending_styles();
  sync_frames();
  for (UniquePointer<Frame>& f : frames_) f->shown = f->placed = false;   // (frame_document() says which are)
  objects_.set_now(env_.now_ms());
  objects_.sync(doc_, object_environment(), base_address(), media_, this);
  RenderOptions options;
  options.media = media_;
  options.styles = this;
  options.objects = &objects_;
  options.frames = this;
  options.focus = focus_;
  options.caret_hidden = !caret_visible_;
  options.open_select = open_select_;
  options.invalid_node = invalid_node_;
  options.invalid_text = invalid_text_.view();
  const bool ok = render_document(doc_, options, out);
  rendered_version_ = doc_.version();
  caret_dirty_ = false;
  rendered_media_ = media_;
  pictured_ = true;
  deliver_object_events();
  if (layout_fonts_) tell_font_news();
  if (ok && bindings_) bindings_->frame_composited();
  return ok;
}

// Hands on what the pictures, videos ... of the page say about themselves, and remembers it.
class Page::MeasuredObjects final : public IObjectSource {
 public:
  MeasuredObjects(IObjectSource& objects, List<MeasuredObject>& list) : objects_(objects), list_(list) { list_.clear(); }
  bool object_info(const dom::Node* element, ObjectInfo* out) override {
    const bool known = objects_.object_info(element, out);
    failed_ = !list_.push_back({element->serial, known, *out}) || failed_;
    return known;
  }
  [[nodiscard]] bool drawing_parts(const dom::Node* svg, List<DrawingPart>* out) override { return objects_.drawing_parts(svg, out); }
  bool failed() const { return failed_; }

 private:
  IObjectSource& objects_;
  List<MeasuredObject>& list_;
  bool failed_ = false;
};

bool Page::kept_layout_holds(const font::FontSet& fonts) {
  if (!kept_.valid || kept_.version != doc_.version() || kept_.styles != style_generation_ || kept_.media != media_ || kept_.focus != focus_ || kept_.fonts != &fonts ||
      kept_.web_fonts.get() != web_fonts_.list().get() || scroll_dirty_ || fonts_dirty_ || scroll_target_ != 0 || scroll_target_top_ || reveal_node_ != 0) return false;
  if (caret_shown_in_ != 0) {   // (the text control scrolls to its caret)
    const dom::Node* control = doc_.by_serial(caret_shown_in_);
    uint32_t start = 0, end = 0, caret = 0;
    if (!control) return false;
    dom::get_selection(control, &start, &end, &caret);
    if (caret != caret_shown_at_) return false;
  }
  for (const MeasuredObject& had : kept_.measured.view()) {   // (a picture that arrived, a video whose size is known now)
    const dom::Node* n = doc_.by_serial(had.serial);
    ObjectInfo now;
    if (!n || objects_.object_info(n, &now) != had.known || now.kind != had.info.kind || now.width != had.info.width || now.height != had.info.height || now.ready != had.info.ready || now.pending != had.info.pending ||
        now.shape_only != had.info.shape_only) return false;
  }
  return true;
}

void Page::paint_options(layout::FontMeasurer& measurer, paint::ScrollOffset window, paint::PaintOptions* out) {
  out->frames = this;
  out->effects = this;
  out->measurer = &measurer;
  out->sheet = &style_cache_;
  out->doc = &doc_;
  out->focus = focus_;
  out->open_select = open_select_;
  out->picker = picker_.open_for() ? &picker_ : nullptr;
  out->colors = colors_.open_for() ? &colors_ : nullptr;
  out->window = window;
  out->window_width = media_.width;
  out->window_height = media_.height;
  out->caret_hidden = !caret_visible_;
  out->scroll_areas = scroll_areas_.view();
}

void Page::keep_hits(const paint::DisplayList& list) {
  hits_ready_ = hit_map_.build(list);
  hit_version_ = doc_.version();
  if (!hits_ready_) [[unlikely]] note_error("elementFromPoint: out of memory keeping the hit map");
}

bool Page::render_picture(PagePicture* out, font::FontSet& fonts) {
  struct Busy {
    bool& on;
    const bool was;
    explicit Busy(bool& flag) : on(flag), was(flag) { on = true; }
    ~Busy() { on = was; }
  } busy{kept_busy_};
  const uint64_t render_started = env_.monotonic_us();
  uint64_t mark = render_started;
  auto lap = [&](uint64_t* into) {
    const uint64_t now = env_.monotonic_us();
    *into += now - mark;
    mark = now;
  };
  prune_fullscreen();
  fetch_pending_styles();
  lap(&phase_.styles_fetch);
  sync_frames();
  objects_.set_now(env_.now_ms());
  objects_.sync(doc_, object_environment(), base_address(), media_, this);
  bool ok = false, laid_out = false;
  const bool retargeted = fragment_pending_;   // (:target may be another element now)
  find_scroll_target();
  if (retargeted) kept_.valid = false;
  // Once for a page without fonts of its own. With them, the first pass says which of them its text is drawn with, and the next one measures with them (a font can
  // turn out not to have a character another one of the family is for). A page with frames may take another one: the pages in them are drawn for the size the layout
  // gives them.
  constexpr uint32_t kMostPasses = 6;
  for (uint32_t pass = 0; pass < kMostPasses; ++pass) {
    out->list.clear();
    draw_frames(fonts);
    start_whole_styles();
    style_cache_.set_viewport(media_.width, media_.height);
    lap(&phase_.styles);
    if (!fonts.use_web_fonts(web_fonts_.list())) [[unlikely]] note_error("Out of memory taking up the page's fonts");
    layout::FontMeasurer measurer(fonts, &style_cache_);
    ok = kept_layout_holds(fonts);
    if (!ok) {
      kept_.valid = kept_.placed = false;
      kept_.version = doc_.version();
      kept_.styles = style_generation_;
      kept_.media = media_;
      kept_.focus = focus_;
      kept_.fonts = &fonts;
      kept_.web_fonts = web_fonts_.list();
      laid_out = true;
      ++layouts_;
      MeasuredObjects measured(objects_, kept_.measured);
      layout::BuildOptions build;
      build.objects = &measured;
      ok = layout::build_box_tree(doc_, style_cache_, build, &kept_.tree);
      lap(&phase_.boxes);
      layout::LayoutOptions layout_options;
      layout_options.viewport_width = layout::LayoutUnit::from_px(media_.width);
      layout_options.viewport_height = layout::LayoutUnit::from_px(media_.height);
      layout_options.measurer = &measurer;
      layout_options.sheet = &style_cache_;
      ok = ok && layout::layout_tree(kept_.tree, layout_options) && settle_scrolling(kept_.tree, measurer, scroll_);
      scroll_dirty_ = scroll_dirty_ && !ok;
      kept_.valid = ok && !measured.failed();
    }
    lap(&phase_.layout);
    if (ok && measure_frames(kept_.tree) && pass + 1 < kMostPasses) continue;
    if (ok) {
      paint::PaintOptions options;
      paint_options(measurer, scroll_, &options);
      ok = paint::build_display_list(kept_.tree, options, &out->list);
    }
    if (!ok || !load_wanted_fonts(out->list, fonts)) break;
    objects_.sync(doc_, object_environment(), base_address(), media_, this);   // (the text in drawings takes up the fonts too)
  }
  // what the <foreignObject>s hold, as pictures that their drawings draw in their places (they are drawn again when those change). A <foreignObject> in a
  // drawing in another's is in the outer picture only once its drawing has been drawn with its picture: painted again, a level deeper each time, until no
  // picture changes. At most once per level of nesting in the document, which is finite, so a drawing that keeps changing what it shows (one that shows
  // itself through <use>) cannot keep it going.
  if (ok && (part_pictures_.count() != 0 || !out->list.parts().empty())) {
    const uint32_t rounds = PartPictures::nesting(out->list, doc_) + 1;
    uint64_t before = part_pictures_.fingerprint();
    for (uint32_t round = 0; round < rounds; ++round) {
      if (!part_pictures_.paint(out->list, fonts, &objects_, doc_)) [[unlikely]] {
        note_error("Out of memory painting what is in the drawings' <foreignObject>s");
        break;
      }
      objects_.sync(doc_, object_environment(), base_address(), media_, this);
      const uint64_t after = part_pictures_.fingerprint();
      if (after == before) break;
      before = after;
    }
  }
  out->scroll_areas.clear();
  if (ok && laid_out) {
    record_geometry(kept_.tree);
    kept_.placed = true;
  }
  for (paint::ScrollArea a : scroll_areas_) {
    if (const BoxRect* box = geometry_.find(a.node); box && box->place != 0) {   // (the pointer is over it where it is drawn)
      a.view = paint::transformed_bounds(places_[box->place], a.view);
      a.visible = paint::transformed_bounds(places_[box->place], a.visible);
    }
    ok = out->scroll_areas.push_back(a) && ok;
  }
  if (ok) ok = describe_frames(out) && merge_fonts(out);
  if (ok) fetch_css_images(out->list);
  else kept_.valid = false;   // (what was recorded may not be of these boxes)
  if (ok) resolve_scroll_target();
  if (ok) keep_hits(out->list);
  lap(&phase_.paint);
  out->document = own_doc_;
  out->shapes = shape_link_;
  out->viewport_width = media_.width;
  rendered_version_ = doc_.version();
  caret_dirty_ = false;
  scroll_dirty_ = frame_scrolled_ = false;
  fonts_dirty_ = false;
  rendered_media_ = media_;
  pictured_ = true;
  deliver_object_events();
  fire_scroll_events();
  tell_font_news();
  if (ok && laid_out && bindings_) {   // (what is on screen has changed: intersection observers look again)
    bindings_->call_hook("__ro_run", nullptr, 0);   // (resize observers first, then intersection observers)
    lap(&phase_.observers);
    bindings_->call_hook("__io_run", nullptr, 0);
    lap(&phase_.intersection);
    flush_errors();
  }
  lap(&phase_.observers_end);
  if (ok && !parent_) look_for_lazy();   // (a page in a frame waits until it is known where that is)
  if (ok && bindings_) bindings_->frame_composited();
  phase_.render += env_.monotonic_us() - render_started;
  return ok;
}

// Fires what the pictures and videos have to say (load, error, loadedmetadata, ended ...) at their elements.
void Page::deliver_object_events() {
  PageObjects::Event e;
  uint32_t guard = 0;
  while (guard++ < 600 && objects_.take_event(&e)) {
    if (!bindings_) continue;
    if (e.source != 0) {   // a MediaSource (sourceopen, sourceclose): the built-in script holds the object
      const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(static_cast<double>(e.source)), DomBindings::HookArg::of(StringView(e.type))};
      bindings_->call_hook("__mse_event", args, 2);
      continue;
    }
    if (StringView(e.type).equals("__tt")) {   // the text tracks of a video: its <track> children changed, or the cues that are active did
      const DomBindings::HookArg arg = DomBindings::HookArg::of(static_cast<double>(e.serial));
      bindings_->call_hook("__tt_event", &arg, 1);
      continue;
    }
    if (StringView(e.type).starts_with("__dash")) {   // a DASH video: its player started or changed quality (script's dashjs-style players hear of it)
      const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(static_cast<double>(e.serial)), DomBindings::HookArg::of(StringView(e.type))};
      bindings_->call_hook("__dash_event", args, 2);
      continue;
    }
    dom::Node* n = doc_.by_serial(e.serial);
    if (!n) continue;
    EventInit init;
    init.bubbles = false;
    init.cancelable = false;
    bindings_->dispatch(n, e.type, init);
  }
  if (bindings_ && bindings_->errors()) {
    String text(allocator_);
    bindings_->take_error(&text);
    note_error(text.view());
  }
}

bool Page::step_objects(double now_ms) {
  if (pip_serial_ != 0) {   // the video was taken out of the page: it leaves the window
    dom::Node* pip = pip_element();
    if (!pip || !dom::is_connected(pip)) {
      env_.close_pip();
      pip_left();
    }
  }
  bool moved = false;
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page) moved |= frames_[i]->page->step_objects(now_ms);
  (void)moved;
  objects_.update(static_cast<uint64_t>(now_ms));
  objects_.animate(doc_, this, object_environment(), base_address());
  if (objects_.take_parts_moved()) {   // (an animation moved a <foreignObject>: its HTML is laid out where it is now, for the next picture and for scripts)
    kept_.valid = false;
    geometry_ready_ = hits_ready_ = false;
  }
  deliver_object_events();
  bool changes = objects_.has_changes();   // (not taken: the host takes them, to know where to draw again)
  for (const UniquePointer<Frame>& f : frames_) changes = changes || (f->page && f->shown && f->page->objects_.has_changes());
  return changes;
}

// --- After the page is up ------------------------------------------------------------------------------------------------------

void Page::set_media(const MediaEnvironment& given) {
  MediaEnvironment media = given;
  media.fullscreen = !fullscreen_stack_.empty();
  if (media == media_) return;
  media_ = media;
  if (!engine_ || !bindings_) return;
  bindings_->update_window_metrics();
  EventInit plain;
  plain.cancelable = false;
  plain.bubbles = false;
  bindings_->dispatch(nullptr, "resize", plain);
  bindings_->media_changed();
  if (bindings_->errors()) {
    String text(allocator_);
    bindings_->take_error(&text);
    note_error(text.view());
  }
}

void Page::set_pointer(uint32_t node_serial, bool pressed) {
  uint32_t inside = 0;
  const Frame* in = frame_of(node_serial, &inside);
  for (const UniquePointer<Frame>& f : frames_)
    if (f->page) f->page->set_pointer(f.get() == in ? inside : 0, f.get() == in && pressed);
  if (dom::frame_tag_of(node_serial)) node_serial = in ? in->serial : 0;   // (in a frame: here the pointer is over the <iframe>)
  if (node_serial == pointer_node_ && pressed == pointer_pressed_) return;
  for (dom::Node* n = doc_.by_serial(pointer_node_); n; n = n->parent) n->ui_state &= static_cast<uint8_t>(~(dom::kUiHover | dom::kUiActive));
  pointer_node_ = node_serial;
  pointer_pressed_ = pressed;
  for (dom::Node* n = doc_.by_serial(node_serial); n; n = n->parent)
    n->ui_state |= static_cast<uint8_t>(dom::kUiHover | (pressed ? dom::kUiActive : 0));
  if (style_sheet().uses_pointer_state()) doc_.touch();
}

// --- Pointer and mouse events ---------------------------------------------------------------------------------------------------------------

// Fires one event at an element, with its place in that element's box. False: prevented.
bool Page::fire_pointer(dom::Node* target, const char* type, const EventInit& init) {
  EventInit at = init;
  // (from the last layout, the one the user sees: a moving mouse must not make the page be laid out again for every event)
  const BoxRect* box = geometry_ready_ ? geometry_.find(target->serial) : nullptr;
  if (box) {
    at.has_offset = true;
    double x = init.client_x + (box->window ? 0 : init.scroll_x), y = init.client_y + (box->window ? 0 : init.scroll_y);
    if (paint::Affine back; box->place != 0 && places_[box->place].invert(&back)) {   // (in the box as it is before it is transformed)
      const double there = back.x_of(x, y);
      y = back.y_of(x, y);
      x = there;
    }
    at.offset_x = x - box->x;
    at.offset_y = y - box->y;
  }
  return bindings_->dispatch(target, type, at);
}

// The pointer went from one element to another (nullptr: from or to outside the page): out and leave of the old one, over and enter of the new one. Enter and
// leave do not bubble: every element the pointer came into or left gets its own.
void Page::pointer_crossed(dom::Node* from, dom::Node* to, EventInit init) {
  init.button = -1;
  init.movement_x = init.movement_y = 0;
  const struct { const char *out, *leave, *over, *enter; } kinds[] = {{"pointerout", "pointerleave", "pointerover", "pointerenter"}, {"mouseout", "mouseleave", "mouseover", "mouseenter"}};
  const uint32_t from_serial = from ? from->serial : 0, to_serial = to ? to->serial : 0;
  for (const auto& kind : kinds) {
    if (&kind == &kinds[1]) {
      if (mouse_suppressed_) break;
      init.button = 0;
    }
    EventInit still = init;      // (enter and leave)
    still.bubbles = still.cancelable = still.composed = false;
    // (a listener may take an element away: each is looked up anew)
    from = doc_.by_serial(from_serial);
    to = doc_.by_serial(to_serial);
    List<uint32_t> chain(allocator_);
    if (from) {
      init.related = still.related = to;
      for (dom::Node* n = from; n && n->is_element(); n = n->parent)
        if (!to || !dom::contains(n, to)) chain.push_back(n->serial);
      (void)fire_pointer(from, kind.out, init);
      for (const uint32_t serial : chain)
        if (dom::Node* n = doc_.by_serial(serial)) (void)fire_pointer(n, kind.leave, still);
    }
    from = doc_.by_serial(from_serial);
    to = doc_.by_serial(to_serial);
    if (to) {
      init.related = still.related = from;
      chain.clear();
      for (dom::Node* n = to; n && n->is_element(); n = n->parent)
        if (!from || !dom::contains(n, from)) chain.push_back(n->serial);
      (void)fire_pointer(to, kind.over, init);
      for (uint64_t i = chain.count(); i-- > 0;)
        if (dom::Node* n = doc_.by_serial(chain[i])) (void)fire_pointer(n, kind.enter, still);
    }
  }
}

bool Page::pointer(const PointerInput& input) {
  // A frame's page takes what happens in it; the page the pointer was in before hears that it left.
  using Kind = PointerInput::Kind;
  const auto tell = [&](uint32_t iframe, PointerInput::Kind kind, uint32_t node) {
    Frame* f = frame_at(iframe);
    if (!f || !f->page) return true;
    PointerInput inside = input;
    inside.kind = kind;
    inside.node = node;
    into_frame(*f, &inside.x, &inside.y);
    return f->page->pointer(inside);
  };
  uint32_t node = input.node, inside = 0;
  const Frame* under_it = input.kind == Kind::Leave ? nullptr : frame_of(node, &inside);
  if (under_it)
    if (dom::Node* modal = modal_dialog())
      if (!dom::contains(modal, doc_.by_serial(under_it->serial))) under_it = nullptr;   // (a frame behind a modal dialog gets nothing)
  uint32_t frame = under_it ? under_it->serial : 0;
  if (dom::frame_tag_of(node)) node = frame;
  if (input.buttons == 0 && input.kind != Kind::Up) press_frame_ = 0;
  if (input.kind == Kind::Down && press_frame_ == 0) press_frame_ = frame ? frame : kOwnPage;
  if (press_frame_ != 0 && (input.kind == Kind::Move || input.kind == Kind::Up)) {   // (what was pressed in a page is let go in it, wherever the pointer is by then)
    const uint32_t held = press_frame_ == kOwnPage ? 0 : press_frame_;
    if (held != frame) inside = 0;
    if (held == 0 || frame_at(held)) frame = held;
  }
  if (input.buttons == 0) press_frame_ = 0;
  const uint32_t was_frame = pointer_frame_;
  if (was_frame != 0 && was_frame != frame) {
    pointer_frame_ = 0;
    (void)tell(was_frame, Kind::Leave, 0);
  }
  if (frame != 0) {
    if (was_frame != frame && pointer_seen_) {
      PointerInput left = input;
      left.kind = Kind::Leave;
      left.node = 0;
      (void)pointer(left);
    }
    pointer_frame_ = frame;
    const bool went_on = tell(frame, input.kind, inside);
    if (input.kind == Kind::Down)
      if (Frame* f = frame_at(frame); f && f->page && f->page->has_focus()) hand_focus_to(frame);   // (the press was in a text field)
    return went_on;
  }
  if (resizing_.node) {
    if (input.kind == Kind::Move) drag_handle(input.x, input.y);
    if (input.kind == Kind::Up || input.kind == Kind::Down || (input.kind == Kind::Move && input.buttons == 0)) resizing_.node = 0;
    if (input.kind != Kind::Leave) return true;
  }
  if (colors_pointer(input)) return true;
  if (text_drag_.node != 0) {
    if (input.kind == Kind::Move && (input.buttons & 1)) drag_text(input.x, input.y);
    else if (input.kind != Kind::Wheel && input.kind != Kind::Leave) end_text_drag();
  }
  if (in_picker(input.x, input.y) && input.kind != Kind::Leave) return true;   // (the panel is not a part of the page: scripts do not hear of it)
  if (input.kind == Kind::Down && input.button == 0 && !modal_dialog() && press_handle(doc_.by_serial(node), input.x, input.y)) return false;   // (no text is selected, and no click follows)
  if (!bindings_) {
    // (no script hears of it, but an animation in a drawing may wait for it)
    const uint32_t before = quiet_node_;
    quiet_node_ = input.kind == Kind::Leave ? 0 : node;
    const uint64_t now = static_cast<uint64_t>(env_.now_ms());
    if (before != quiet_node_) {
      if (const dom::Node* n = doc_.by_serial(before)) objects_.heard(doc_, n, "mouseout", true, now);
      if (const dom::Node* n = doc_.by_serial(quiet_node_)) objects_.heard(doc_, n, "mouseover", true, now);
    }
    const char* const type = input.kind == Kind::Down ? "mousedown" : input.kind == Kind::Up ? "mouseup" : input.kind == Kind::Move ? "mousemove" : nullptr;
    if (const dom::Node* n = doc_.by_serial(quiet_node_); n && type) objects_.heard(doc_, n, type, true, now);
    if (input.kind == Kind::Down && input.button == 0) press_text(doc_.by_serial(node), input);
    return true;
  }
  EventInit init;
  init.client_x = input.x - scroll_.x;
  init.client_y = input.y - scroll_.y;
  init.scroll_x = scroll_.x;
  init.scroll_y = scroll_.y;
  init.buttons = input.buttons;
  init.ctrl = input.ctrl;
  init.shift = input.shift;
  init.alt = input.alt;
  if (pointer_seen_ && input.kind != Kind::Wheel) {
    init.movement_x = input.x - pointer_x_;
    init.movement_y = input.y - pointer_y_;
  }
  pointer_x_ = input.x;
  pointer_y_ = input.y;
  pointer_seen_ = input.kind != Kind::Leave;
  bindings_->set_pointer_buttons(input.buttons);

  dom::Node* under = nullptr;
  if (input.kind != Kind::Leave) {
    under = doc_.by_serial(node);
    while (under && !under->is_element()) under = under->parent;      // (a text answers for the element it is in)
    if (!under || !dom::is_connected(under)) under = doc_.document_element();
    if (dom::Node* modal = modal_dialog())
      if (under && !dom::contains(modal, under)) under = modal;      // (the page behind a modal dialog gets nothing)
  }
  // What a script asked for with setPointerCapture() or releasePointerCapture() since the last event takes effect.
  const auto follow_capture = [&] {
    const uint32_t wanted = bindings_->pointer_capture();
    if (wanted == captured_node_) return;
    EventInit told = init;
    told.cancelable = false;
    told.button = -1;
    if (dom::Node* old = doc_.by_serial(captured_node_)) (void)fire_pointer(old, "lostpointercapture", told);
    captured_node_ = wanted;
    dom::Node* now = doc_.by_serial(wanted);
    if (now && dom::is_connected(now)) {
      (void)fire_pointer(now, "gotpointercapture", told);
    } else if (wanted != 0) {
      captured_node_ = 0;
      bindings_->clear_pointer_capture();
    }
  };
  follow_capture();
  dom::Node* target = captured_node_ ? doc_.by_serial(captured_node_) : under;
  dom::Node* over = doc_.by_serial(over_node_);
  if (over && !dom::is_connected(over)) over = nullptr;
  if (over != target) {
    over_node_ = target ? target->serial : 0;
    pointer_crossed(over, target, init);
  }
  bool wanted = true;
  // (the listeners of one event may take the target away or capture the pointer: it is looked up again before the next)
  const uint32_t serial = target ? target->serial : 0;
  const auto fire_at_target = [&](const char* type, const EventInit& what) {
    dom::Node* n = doc_.by_serial(serial);
    return !n || fire_pointer(n, type, what);
  };
  switch (input.kind) {
    case Kind::Move: {
      EventInit moved = init;
      moved.button = -1;
      (void)fire_at_target("pointermove", moved);
      if (!mouse_suppressed_) (void)fire_at_target("mousemove", init);
      break;
    }
    case Kind::Down: {
      init.button = input.button;
      init.detail = input.clicks;
      press_clicks_ = input.clicks;
      EventInit first = init;
      first.detail = 0;
      // (a second button pressed while one is held is a pointermove with the button's number, as the specification of pointer events says)
      const bool chorded = (input.buttons & (input.buttons - 1)) != 0;
      const bool taken = fire_at_target(chorded ? "pointermove" : "pointerdown", first);
      if (!chorded && !taken) mouse_suppressed_ = true;
      press_prevented_ = false;
      if (!mouse_suppressed_ && !fire_at_target("mousedown", init)) {
        press_prevented_ = true;
        wanted = false;
      }
      if (wanted && input.button == 0 && !chorded) press_text(doc_.by_serial(node), input);
      break;
    }
    case Kind::Up: {
      init.button = input.button;
      init.detail = input.clicks;
      EventInit first = init;
      first.detail = 0;
      (void)fire_at_target(input.buttons != 0 ? "pointermove" : "pointerup", first);
      if (!mouse_suppressed_) (void)fire_at_target("mouseup", init);
      if (input.buttons == 0) {
        mouse_suppressed_ = false;
        bindings_->clear_pointer_capture();
        follow_capture();
      }
      break;
    }
    case Kind::Wheel: {
      init.wheel_x = input.wheel_x;
      init.wheel_y = input.wheel_y;
      init.cancelable = input.waits;
      dom::Node* n = under ? doc_.by_serial(under->serial) : nullptr;   // (a captured pointer does not capture the wheel)
      wanted = !n || fire_pointer(n, "wheel", init);
      break;
    }
    case Kind::Leave: break;
  }
  deliver_object_events();
  flush_errors();
  return wanted;
}

void Page::hand_focus_to(uint32_t frame) {
  if (frame != 0 && focus_) set_focus(nullptr);
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->serial != frame && frames_[i]->page && frames_[i]->page->has_focus()) frames_[i]->page->blur();
  active_frame_ = frame;
}

void Page::click(uint32_t node_serial, int32_t x, int32_t y, uint8_t object, int32_t lx, int32_t ly, uint32_t w, uint32_t h) {
  if (dom::frame_tag_of(node_serial)) {   // in a frame: its page takes it
    uint32_t inside = 0;
    const Frame* in = frame_of(node_serial, &inside);
    if (!in) return;
    if (dom::Node* modal = modal_dialog())
      if (!dom::contains(modal, doc_.by_serial(in->serial))) return;   // (the page behind a modal dialog does not take clicks)
    const uint32_t frame = in->serial;
    hand_focus_to(frame);
    if (Frame* f = frame_at(frame); f && f->page) {
      into_frame(*f, &x, &y);
      f->page->click(inside, x, y, object, lx, ly, w, h);
    }
    return;
  }
  dom::Node* n = doc_.by_serial(node_serial);
  if (!n) return;
  if (dom::Node* modal = modal_dialog())
    if (!dom::contains(modal, n)) return;   // (the page behind a modal dialog does not take clicks)
  hand_focus_to(0);
  struct PressEnds {      // (what the page said about the press holds until the click it made is over)
    bool& prevented;
    ~PressEnds() { prevented = false; }
  } press_ends{press_prevented_};
  if (in_picker(x, y) && colors_.open_for()) {
    if (colors_.in_window()) x -= scroll_.x, y -= scroll_.y;
    ColorPanel::Outcome did;
    if (colors_pressed_) did.close = paint::IRect{x, y, 1, 1}.intersection(colors_.done()).width > 0;
    else did = colors_.press(x, y);   // (nobody said that the button went down)
    colors_.release();
    colors_pressed_ = false;
    return colors_did(did);
  }
  if (in_picker(x, y)) return picker_did(picker_.in_window() ? picker_.click(allocator_, x - scroll_.x, y - scroll_.y) : picker_.click(allocator_, x, y));
  click_x_ = x, click_y_ = y;
  struct Click {
    bool& on;
    explicit Click(bool& flag) : on(flag) { on = true; }
    ~Click() { on = false; }
  } click_now{clicking_};
  if (!press_prevented_) press_focus(n);
  if (double inside_x, inside_y; n->is_tag("input") && dom::input_type(n) == dom::InputType::Image && place_in_box(n->serial, x, y, &inside_x, &inside_y)) {   // (it sends the place)
    const auto kept = [](double v) { return static_cast<uint16_t>(v < 0 ? 0 : v > 65534 ? 65534 : v); };
    n->caret = kept(inside_x), n->anchor = kept(inside_y);
  }
  if (!bindings_) {   // no scripts: a click only follows a link, or starts an animation
    objects_.heard(doc_, n, "click", true, static_cast<uint64_t>(env_.now_ms()));
    if ((object == static_cast<uint8_t>(ObjectKind::Video) || object == static_cast<uint8_t>(ObjectKind::Audio)) && objects_.object_clicked(node_serial, lx, ly, w, h)) return;
    if (activate_control(n)) return;
    for (dom::Node* a = n; a && a->is_element(); a = a->parent) {
      StringView href;
      if (a->is_tag("a") && dom::get_attribute(a, "href", &href) && !href.empty()) {
        String target(allocator_);
        const bool place = href.starts_with('#');
        if (place && without_fragment(base_address()).equals(without_fragment(address_.view()))) {
          set_hash(href);
          return;
        }
        const bool known = resolve(href, &target);
        if (place) {   // (with a <base> of another page this is a place in that one)
          const uint64_t old = target.view().find('#');
          if (old != StringView::npos) target.truncate(old);
          target.append(href);
        }
        if (known) navigate_target(target.view(), dom::browsing_target(a), dom::opens_without_opener(a));
        return;
      }
    }
    return;
  }
  EventInit init;
  init.client_x = x - scroll_.x;
  init.client_y = y - scroll_.y;
  init.scroll_x = scroll_.x;
  init.scroll_y = scroll_.y;
  init.detail = press_clicks_;
  const bool twice = press_clicks_ == 2;
  press_clicks_ = 1;
  if (fire_pointer(n, "click", init)) {
    if ((object == static_cast<uint8_t>(ObjectKind::Video) || object == static_cast<uint8_t>(ObjectKind::Audio)) && objects_.object_clicked(node_serial, lx, ly, w, h)) {
      // (the control bar or the picture of a video took it)
    } else {
      bindings_->activate(n);
    }
  }
  if (twice)
    if (dom::Node* again = doc_.by_serial(node_serial)) (void)fire_pointer(again, "dblclick", init);
  deliver_object_events();
  if (bindings_->errors()) {
    String text(allocator_);
    bindings_->take_error(&text);
    note_error(text.view());
  }
}

bool Page::run_due_timers(double now_ms) {
  bool any_frame = false;
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page) any_frame |= frames_[i]->page->run_due_timers(now_ms);
  if (env_.page_hub().pending(hub_id_, storage_origin(), hub_seen_)) {
    poll_hub();
    any_frame = true;
  }
  if (!messages_.empty()) {
    deliver_messages();
    any_frame = true;
  }
  if (worker_runtime_ && worker_runtime_closed()) return true;   // (close(): nothing of the worker runs after the task that called it)
  if (sw_client_ != 0) {
    if (ServiceWorkerHub* hub = env_.service_workers()) {
      if (hub->busy()) {
        hub->pump(env_.now_ms());
        any_frame = true;
      }
      if (hub->client_has_events(sw_client_)) {
        deliver_sw_events();
        any_frame = true;
      }
    }
  }
  if (!engine_) return any_frame;
  double due;
  if (!engine_->next_timer(&due) || due > now_ms) return any_frame;
  String error(allocator_);
  engine_->run_due_timers(now_ms, 50, &error);
  if (!error.empty()) script_error(error.view());
  if (bindings_ && bindings_->errors()) {
    String text(allocator_);
    bindings_->take_error(&text);
    note_error(text.view());
  }
  return true;
}

bool Page::next_timer(double* due_ms) {
  bool any = engine_ && engine_->next_timer(due_ms);
  for (uint64_t i = 0; i < frames_.count(); ++i) {
    double due;
    if (frames_[i]->page && frames_[i]->page->next_timer(&due) && (!any || due < *due_ms)) {
      *due_ms = due;
      any = true;
    }
  }
  if (!messages_.empty() || env_.page_hub().pending(hub_id_, storage_origin(), hub_seen_)) {   // (a message waits to be delivered: now)
    *due_ms = 1;
    any = true;
  }
  if (sw_client_ != 0) {   // (a service worker has something to tell this document, or a worker waits for its next step)
    ServiceWorkerHub* hub = env_.service_workers();
    if (hub && (hub->client_has_events(sw_client_) || hub->busy())) {
      *due_ms = 1;
      any = true;
    }
  }
  if (objects_.animating()) {   // (a playing video, an animated picture: the next frame)
    const double frame = static_cast<double>(env_.now_ms()) + 33;
    if (!any || frame < *due_ms) *due_ms = frame;
    any = true;
  }
  if (const double wait = objects_.motion_wait(); wait >= 0) {   // (an animation in a drawing)
    const double next = static_cast<double>(env_.now_ms()) + (wait > 33 ? wait : 33);
    if (!any || next < *due_ms) *due_ms = next;
    any = true;
  }
  return any;
}

bool Page::take_scroll_request(paint::ScrollOffset* to) {
  if (!scroll_asked_) return false;
  *to = scroll_request_;
  scroll_asked_ = false;
  return true;
}

// --- the clipboard ----------------------------------------------------------------------------------------------------------------------

bool Page::fire_clipboard(dom::Node* target, StringView type) {
  if (!bindings_ || !target) return false;
  const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(target), DomBindings::HookArg::of(type)};
  String result(allocator_);
  bindings_->call_hook("__clip_event", args, 2, &result);
  flush_errors();
  doc_.touch();
  return result.view().equals("1");
}

void Page::page_clipboard_key(dom::Node* target, char key) {
  if (!bindings_) return;
  dom::Node* at = target ? target : doc_.body();
  if (!at) at = doc_.document_element();
  const char which = key >= 'A' && key <= 'Z' ? static_cast<char>(key + 32) : key;
  if (which == 'a') {
    bindings_->call_hook("__select_all", nullptr, 0);
  } else if (which == 'c') {
    if (!fire_clipboard(at, "copy")) bindings_->call_hook("__clip_copy_selection", nullptr, 0);
  } else if (which == 'x') {
    fire_clipboard(at, "cut");
  } else {
    fire_clipboard(at, "paste");
  }
  flush_errors();
  doc_.touch();
}

// --- leaving, and where the page scrolls to --------------------------------------------------------------------------------------------

bool Page::before_unload() {
  if (!bindings_) return false;
  String result(allocator_);
  bindings_->call_hook("__page_beforeunload", nullptr, 0, &result);
  flush_errors();
  return result.view().equals("1");
}

void Page::unload() {
  if (!bindings_) return;
  bindings_->call_hook("__page_unload", nullptr, 0);
  flush_errors();
}

void Page::set_visible(bool visible) {
  if (hidden_ == !visible) return;
  hidden_ = !visible;
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page) frames_[i]->page->set_visible(visible);
  if (!bindings_) return;
  const DomBindings::HookArg arg = DomBindings::HookArg::of(hidden_);
  bindings_->call_hook("__page_visibility", &arg, 1);
  flush_errors();
}

bool Page::scroll_restoration_manual() {
  if (!bindings_) return false;
  String result(allocator_);
  bindings_->call_hook("__scroll_manual", nullptr, 0, &result);
  return result.view().equals("1");
}

bool Page::meta_refresh(double* seconds, String* address) {
  for (dom::Node* n = doc_.root(); n; n = dom::next_in_tree(n, doc_.root())) {
    StringView equiv, content;
    if (!n->is_tag("meta") || !dom::get_attribute(n, "http-equiv", &equiv) || !equiv.equals_ignore_case("refresh") || !dom::get_attribute(n, "content", &content)) continue;
    // "5", "5; url=next.html", "0;next.html": the delay, then separator(s), then an optional "url=" and the address
    const StringView text = content.trimmed();
    uint64_t i = 0;
    double delay = 0;
    bool digits = false;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
      if (delay < 1e9) delay = delay * 10 + (text[i] - '0');
      digits = true;
      ++i;
    }
    if (!digits) continue;
    if (i < text.size() && text[i] == '.') {   // (a fraction is dropped)
      ++i;
      while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
    }
    StringView rest = text.substr(i).trimmed();
    if (!rest.empty() && rest[0] != ';' && rest[0] != ',') continue;
    if (!rest.empty()) rest = rest.substr(1).trimmed();
    if (rest.size() >= 3 && rest.first(3).equals_ignore_case("url")) {
      rest = rest.substr(3).trimmed();
      if (!rest.empty() && rest[0] == '=') rest = rest.substr(1).trimmed();
    }
    if (!rest.empty() && (rest[0] == '"' || rest[0] == '\'')) {
      const char quote = rest[0];
      rest = rest.substr(1);
      const uint64_t end = rest.find(quote);
      if (end != StringView::npos) rest = rest.first(end);
    }
    *seconds = delay;
    if (rest.empty()) address->assign(address_.view());
    else if (!resolve(rest, address)) continue;
    return true;
  }
  return false;
}

void Page::scroll_node_into_view(dom::Node* node) {
  if (node) scroll_node_ = node->serial;
}

// Remembers where every element's box ended up, in pixels from the top left of the document (the first box of an element is its own; boxes are relative to
// their parent's border box, so the offsets of the ancestors are added on the way down).
void Page::record_geometry(const layout::BoxTree& tree) {
  geometry_.clear();
  inline_pieces_.clear();
  text_pieces_.clear();
  text_indexed_ = false;
  places_.clear();
  if (!places_.push_back(paint::Affine())) [[unlikely]] return note_error("Out of memory keeping where the boxes are");
  geometry_ready_ = true;
  geometry_version_ = doc_.version();
  geometry_serials_ = doc_.node_count();
  if (geometry_scrolled_) hits_ready_ = false;   // (those of before a script scrolled; keep_hits)
  geometry_scrolled_ = false;
  geometry_fonts_ = false;
  if (tree.empty()) return;
  struct Pending {
    layout::BoxId id;
    int64_t x100, y100;   // where the parent's border box is, in hundredths of a pixel
    bool window;          // ... in the window: it is fixed to it
    uint32_t place;       // what the transforms around it do to it (places_)
  };
  List<Pending> stack(allocator_);
  stack.push_back({tree.root(), 0, 0, false, 0});
  while (stack.count() > 0) {
    const Pending p = stack[stack.count() - 1];
    stack.remove_at(stack.count() - 1);
    const layout::Box& b = tree.box(p.id);
    const int64_t x = p.x100 + b.x.to_px100(), y = p.y100 + b.y.to_px100();
    const bool window = b.out_of_flow && b.containing_block == tree.root() ? b.fixed_to_window : p.window;
    // (everything in a box with a transform is moved with it: no containing block is further out)
    uint32_t place = p.place;
    if (paint::Affine own; paint::box_transform(b, layout::LayoutUnit::from_px100(x), layout::LayoutUnit::from_px100(y), style_cache_, &own)) {
      if (places_.push_back(places_[place] * own)) place = static_cast<uint32_t>(places_.count() - 1);
      else note_error("Out of memory keeping where the boxes are");
    }
    if (b.fragments.count() != 0) record_inline_boxes(tree, b, x, y, window, place);   // (before the inline boxes themselves come up)
    if (b.node != 0 && !geometry_.contains(b.node)) {
      BoxRect r;
      r.x = static_cast<double>(x) / 100.0;
      r.y = static_cast<double>(y) / 100.0;
      r.width = static_cast<double>(b.width.to_px100()) / 100.0;
      r.height = static_cast<double>(b.height.to_px100()) / 100.0;
      if (b.kind != layout::BoxKind::Inline) {   // (an inline box that is not replaced has no content box of its own)
        const double cw = r.width - static_cast<double>((b.border.horizontal() + b.padding.horizontal()).to_px100()) / 100.0;
        const double ch = r.height - static_cast<double>((b.border.vertical() + b.padding.vertical()).to_px100()) / 100.0;
        r.content_width = cw < 0 ? 0 : cw;
        r.content_height = ch < 0 ? 0 : ch;
      }
      r.window = window;
      r.place = place;
      r.padding_left = static_cast<double>(b.padding.left.to_px100()) / 100.0;
      r.padding_top = static_cast<double>(b.padding.top.to_px100()) / 100.0;
      r.content_left = r.padding_left + static_cast<double>(b.border.left.to_px100()) / 100.0;
      r.content_top = r.padding_top + static_cast<double>(b.border.top.to_px100()) / 100.0;
      r.clips = b.style.overflow_x != Overflow::Visible || b.style.overflow_y != Overflow::Visible;
      geometry_.put(b.node, r);
    }
    for (uint64_t i = 0; i < b.children.count(); ++i) stack.push_back({b.children[i], x, y, window, place});
  }
}

// What scripts measure comes from the last layout. Before the first picture there is none: a script that runs while the page is still being read makes one of what
// has been read so far, and again when more of it is there, so that the sizes it gets are right. The same goes for what is at a point of the page (`hits`).
bool Page::ensure_geometry(bool hits) {
  const bool loaded = !pictured_ && load_told_ && !objects_early_, ready = hits ? hits_ready_ && !geometry_scrolled_ : geometry_ready_;
  if (ready && !loaded && (hits ? hit_version_ : geometry_version_) == doc_.version()) return true;
  if (loaded) {   // (who waited for `load` finds the pictures of the page in place, at their sizes)
    objects_early_ = true;
    objects_.sync(doc_, object_environment(), base_address(), media_, this);
  }
  refresh_geometry(!ready, hits);
  return hits ? hits_ready_ : geometry_ready_;
}

// A script asks for a size after the page changed: the boxes are made and laid out again (not painted), so that what it measures is what is there now. A page
// that changes and measures in turn lays out on every read, as in other browsers, but may not do so for ever: there is a credit of kMostLayoutCredit for it, which
// grows again by a quarter of the time that passes. Without credit the sizes are the last ones.
void Page::refresh_geometry(bool force, bool hits) {
  if (!layout_fonts_ || geometry_busy_) return;
  const uint64_t started = env_.monotonic_us();
  if (started > geometry_done_us_) layout_credit_us_ += static_cast<int64_t>((started - geometry_done_us_) / 4);
  layout_credit_us_ = layout_credit_us_ > kMostLayoutCredit ? kMostLayoutCredit : layout_credit_us_;
  geometry_done_us_ = started;
  if (!force && layout_credit_us_ <= 0) return;
  geometry_busy_ = true;
  kept_.valid = kept_.placed = false;   // (scroll_areas_ is of the tree made here from now on)
  start_whole_styles();
  style_cache_.set_viewport(media_.width, media_.height);
  layout::BuildOptions build;
  build.objects = &objects_;
  if (!layout_fonts_->use_web_fonts(web_fonts_.list())) [[unlikely]] note_error("Out of memory taking up the page's fonts");
  layout::FontMeasurer measurer(*layout_fonts_, &style_cache_);
  layout::BoxTree own(allocator_);
  layout::BoxTree& tree = kept_busy_ ? own : kept_.tree;   // (a picture is being made from the other one)
  bool ok = layout::build_box_tree(doc_, style_cache_, build, &tree);
  if (ok) {
    layout::LayoutOptions layout_options;
    layout_options.viewport_width = layout::LayoutUnit::from_px(media_.width);
    layout_options.viewport_height = layout::LayoutUnit::from_px(media_.height);
    layout_options.measurer = &measurer;
    layout_options.sheet = &style_cache_;
    ok = layout::layout_tree(tree, layout_options) && settle_scrolling(tree, measurer, window_scroll());
  }
  if (ok) record_geometry(tree);
  if (ok && !kept_busy_) {
    kept_.placed = true;
    kept_.version = doc_.version();
    kept_.styles = style_generation_;
    kept_.media = media_;
  }
  if (ok && hits) {
    paint::PaintOptions options;
    paint_options(measurer, window_scroll(), &options);
    paint::DisplayList list(allocator_);
    if (paint::build_display_list(tree, options, &list)) keep_hits(list);
    else note_error("elementFromPoint: out of memory painting the page");
  }
  geometry_done_us_ = env_.monotonic_us();
  layout_credit_us_ -= static_cast<int64_t>(geometry_done_us_ - started);
  geometry_busy_ = false;
}

// The inline boxes and the texts whose pieces are on the lines of `container`, whose border box is at (x100, y100) in hundredths of a pixel: each covers all its pieces.
void Page::record_inline_boxes(const layout::BoxTree& tree, const layout::Box& container, int64_t x100, int64_t y100, bool window, uint32_t place) {
  for (const layout::Fragment& f : container.fragments.view()) {
    if (f.box == layout::kNoBox) continue;
    const layout::Box& b = tree.box(f.box);
    if (b.node == 0) continue;
    if (b.kind == layout::BoxKind::Text) {
      TextPiece t;
      t.node = b.node;
      t.offset = f.text_offset;
      t.length = f.text_length;
      t.place = place;
      t.window = window;
      t.first_space = b.text.size() > 0 && b.text[0] == ' ';
      t.right_to_left = f.right_to_left;
      t.join_before = f.join_before;
      t.join_after = f.join_after;
      t.box = {static_cast<double>(x100 + f.x.to_px100()) / 100.0, static_cast<double>(y100 + f.y.to_px100()) / 100.0, static_cast<double>(f.width.to_px100()) / 100.0,
               static_cast<double>(f.height.to_px100()) / 100.0};
      if (!text_pieces_.push_back(t)) [[unlikely]] note_error("Out of memory keeping where the lines are");
      continue;
    }
    if (b.kind != layout::BoxKind::Inline) continue;
    BoxRect piece;
    piece.pieces = true;
    piece.window = window;
    piece.place = place;
    piece.x = static_cast<double>(x100 + f.x.to_px100()) / 100.0;
    piece.y = static_cast<double>(y100 + f.y.to_px100()) / 100.0;
    piece.width = static_cast<double>(f.width.to_px100()) / 100.0;
    piece.height = static_cast<double>(f.height.to_px100()) / 100.0;
    const BoxRect* known = geometry_.find(b.node);
    if (known && !known->pieces) continue;
    if (!inline_pieces_.push_back({b.node, {piece.x, piece.y, piece.width, piece.height}})) [[unlikely]] note_error("Out of memory keeping where the lines are");
    if (known) {
      const double right = known->x + known->width > piece.x + piece.width ? known->x + known->width : piece.x + piece.width;
      const double bottom = known->y + known->height > piece.y + piece.height ? known->y + known->height : piece.y + piece.height;
      piece.x = known->x < piece.x ? known->x : piece.x;
      piece.y = known->y < piece.y ? known->y : piece.y;
      piece.width = right - piece.x;
      piece.height = bottom - piece.y;
    }
    geometry_.put(b.node, piece);
  }
}

// --- Boxes that scroll ----------------------------------------------------------------------------------------------------------------

bool Page::settle_scrolling(layout::BoxTree& tree, layout::FontMeasurer& measurer, paint::ScrollOffset window) {
  const dom::Node* html = doc_.document_element();
  const dom::Node* body = doc_.body();
  bool ok = true;
  if (scroll_target_ != 0) ok = paint::scroll_into_view(tree, scroll_target_, true, &scroll_offsets_, &style_cache_);
  if (ok && reveal_node_ != 0) ok = paint::scroll_into_view(tree, reveal_node_, false, &scroll_offsets_, &style_cache_);
  // the text control that has the focus shows its caret, when that moved (else it stays where the wheel brought it); one that lost it shows its start again
  const dom::Node* control = focused();
  uint32_t start = 0, end = 0, caret = 0;
  if (control && (control->is_tag("textarea") || (control->is_tag("input") && dom::is_text_field(dom::input_type(control))))) dom::get_selection(control, &start, &end, &caret);
  else control = nullptr;
  const uint32_t serial = control ? control->serial : 0;
  if (caret_shown_in_ != 0 && caret_shown_in_ != serial) {
    const dom::Node* left = doc_.by_serial(caret_shown_in_);
    if (left && left->is_tag("input")) scroll_offsets_.remove(caret_shown_in_);
  }
  if (ok && control && (caret_shown_in_ != serial || caret_shown_at_ != caret)) ok = paint::scroll_to_caret(tree, control, measurer, &scroll_offsets_);
  caret_shown_in_ = serial;
  caret_shown_at_ = caret;
  ok = ok && paint::apply_scrolling(tree, html ? html->serial : 0, body ? body->serial : 0, &scroll_offsets_, &scroll_areas_, {window.x, window.y, media_.width, media_.height}, &page_sticks_,
                                    &style_cache_);
  if (ok && tree.root() != layout::kNoBox) extent_w_ = tree.box(tree.root()).width.round(), extent_h_ = tree.box(tree.root()).height.round(), extent_left_ = tree.reach_left();
  return ok;
}

bool Page::scroll_box(dom::Node* node, ScrollBox* out) {
  if (!node || !ensure_geometry()) return false;
  for (const paint::ScrollArea& a : scroll_areas_) {
    if (a.node != node->serial) continue;
    *out = {a.x, a.y, a.max_x, a.max_y, a.view.width, a.view.height, a.min_x};
    return true;
  }
  return false;
}

void Page::scroll_box_to(dom::Node* node, int32_t x, int32_t y) {
  if (!node) return;
  ScrollBox box;
  const bool known = scroll_box(node, &box);
  // (a box that does not scroll, and does not need to as far as is known, stays; one that was not laid out yet goes there when it is)
  const bool laid_out = geometry_ready_ && geometry_.contains(node->serial);
  if (!known && laid_out) return;
  x = known && x < box.min_x ? box.min_x : known && x > box.max_x ? box.max_x : x;
  y = y < 0 ? 0 : known && y > box.max_y ? box.max_y : y;
  if (known && x == box.x && y == box.y) return;
  if (!scroll_offsets_.put(node->serial, {x, y})) [[unlikely]] return;
  for (paint::ScrollArea& a : scroll_areas_)
    if (a.node == node->serial) a.x = x, a.y = y;
  scroll_dirty_ = geometry_scrolled_ = true;
  bool told = false;
  for (const uint32_t n : scrolled_) told = told || n == node->serial;
  if (!told) scrolled_.push_back(node->serial);
}

void Page::scroll_area_to(uint32_t node, int32_t x, int32_t y) {
  uint32_t inside = 0;
  if (dom::frame_tag_of(node)) {
    if (Frame* f = frame_of(node, &inside)) f->page->scroll_area_to(inside, x, y);
    return;
  }
  if (Frame* f = frame_at(node); f && f->page && f->picture) {   // the page in a frame
    frame_scrolled_ = true;   // (this page is drawn again, with the other one somewhere else in it: its own picture stays)
    f->page->set_scroll(f->reach({x, y}));
    return;
  }
  scroll_box_to(doc_.by_serial(node), x, y);
}

void Page::fire_scroll_events() {
  if (scrolled_.count() == 0) return;
  List<uint32_t> nodes(allocator_);   // (a listener may scroll again: that is heard of after the next picture)
  for (const uint32_t n : scrolled_) nodes.push_back(n);
  scrolled_.clear();
  if (!bindings_) return;
  for (const char* type : {"scroll", "scrollend"})
    for (const uint32_t serial : nodes.view()) {
      dom::Node* n = doc_.by_serial(serial);
      if (!n) continue;
      EventInit init;
      init.bubbles = false;
      init.cancelable = false;
      bindings_->dispatch(n, type, init);
    }
  flush_errors();
}

bool Page::node_rect(dom::Node* node, double* rect8) {
  if (!node || !dom::is_connected(node) || !ensure_geometry()) return false;
  if (geometry_scrolled_ || geometry_fonts_) refresh_geometry(true);   // (a script scrolled a box, or loaded a font, and asks where things are now)
  const BoxRect* r = geometry_.find(node->serial);
  if (!r && node->serial > geometry_serials_) {   // (an element made since the last layout has no box in it yet: the budget would make it 0 x 0, and
    refresh_geometry(true);                      // YouTube's grid, reading its width as 0, then waits for a resize that never comes)
    r = geometry_.find(node->serial);
  }
  if (!r) return false;
  const paint::ScrollOffset window = r->window ? window_scroll() : paint::ScrollOffset();
  rect8[0] = r->x + window.x;
  rect8[1] = r->y + window.y;
  rect8[2] = r->width;
  rect8[3] = r->height;
  rect8[4] = r->content_width;
  rect8[5] = r->content_height;
  rect8[6] = r->padding_left;
  rect8[7] = r->padding_top;
  return true;
}

bool Page::node_boxes(dom::Node* node, List<NodeBox>* out) {
  double r[8];
  out->clear();
  if (!node_rect(node, r)) {   // (a shape in a drawing has no box in the layout: it is as large as its geometry, without the stroke)
    SvgPlace shape;
    double m[6];
    if (!node || !svg_place(node, &shape, m) || !shape.has_box) return false;
    paint::Affine to;
    to.a = m[0], to.b = m[1], to.c = m[2], to.d = m[3], to.e = m[4], to.f = m[5];
    return out->push_back(bounds_under(to, {shape.x, shape.y, shape.box_width, shape.box_height}));
  }
  const BoxRect* box = geometry_.find(node->serial);
  if (!box) [[unlikely]] return false;
  const paint::ScrollOffset window = box->window ? window_scroll() : paint::ScrollOffset();
  const auto add = [&](const NodeBox& laid_out) {
    NodeBox shown = bounds_of(box->place, laid_out);
    shown.x += window.x;
    shown.y += window.y;
    return out->push_back(shown);
  };
  if (!box->pieces) return add({box->x, box->y, box->width, box->height});
  for (const InlinePiece& piece : inline_pieces_.view())
    if (piece.node == node->serial && !add(piece.box)) [[unlikely]] return false;
  return true;
}

bool Page::svg_place(dom::Node* element, SvgPlace* out, double* screen) {
  if (!element || !element->is_element() || !dom::is_connected(element) || !objects_.place_in_svg(doc_, element, this, out)) return false;
  if (!screen) return true;
  double r[8];
  dom::Node* const svg = doc_.by_serial(out->drawing);
  if (!svg || !node_rect(svg, r)) return false;
  const BoxRect* box = geometry_.find(out->drawing);
  if (!box || out->width == 0 || out->height == 0) return false;
  const double* const in = out->matrix;
  paint::Affine m;
  m.a = in[0], m.b = in[1], m.c = in[2], m.d = in[3], m.e = in[4], m.f = in[5];
  paint::Affine fit = paint::Affine::translation(box->x + box->content_left, box->y + box->content_top);   // (the drawing is stretched over the content box)
  fit.a = box->content_width / out->width;
  fit.d = box->content_height / out->height;
  const paint::ScrollOffset window = box->window ? window_scroll() : paint::ScrollOffset();
  m = paint::Affine::translation(window.x, window.y) * places_[box->place] * fit * m;
  screen[0] = m.a, screen[1] = m.b, screen[2] = m.c, screen[3] = m.d, screen[4] = m.e, screen[5] = m.f;
  return true;
}

IDomHost::NodeBox Page::bounds_of(uint32_t place, const NodeBox& box) const { return place == 0 ? box : bounds_under(places_[place], box); }

IDomHost::NodeBox Page::bounds_under(const paint::Affine& m, const NodeBox& box) {
  const double right = box.x + box.width, bottom = box.y + box.height;
  const double xs[4] = {m.x_of(box.x, box.y), m.x_of(right, box.y), m.x_of(box.x, bottom), m.x_of(right, bottom)};
  const double ys[4] = {m.y_of(box.x, box.y), m.y_of(right, box.y), m.y_of(box.x, bottom), m.y_of(right, bottom)};
  double left = xs[0], top = ys[0], far_x = xs[0], far_y = ys[0];
  for (uint32_t i = 1; i < 4; ++i) {
    left = xs[i] < left ? xs[i] : left;
    top = ys[i] < top ? ys[i] : top;
    far_x = xs[i] > far_x ? xs[i] : far_x;
    far_y = ys[i] > far_y ? ys[i] : far_y;
  }
  return {left, top, far_x - left, far_y - top};
}

bool Page::node_bounds(dom::Node* node, NodeBox* out) {
  List<NodeBox> boxes(allocator_);
  if (!node_boxes(node, &boxes) || boxes.empty()) return false;
  *out = boxes[0];   // (if all of them are empty)
  bool any = false;
  double right = 0, bottom = 0;
  for (const NodeBox& b : boxes.view()) {
    if (b.width == 0 && b.height == 0) continue;
    const double far_x = b.x + b.width, far_y = b.y + b.height;
    out->x = any && out->x < b.x ? out->x : b.x;
    out->y = any && out->y < b.y ? out->y : b.y;
    right = any && right > far_x ? right : far_x;
    bottom = any && bottom > far_y ? bottom : far_y;
    any = true;
  }
  if (any) out->width = right - out->x, out->height = bottom - out->y;
  return true;
}

int Page::node_clips(dom::Node* node) {
  if (!node || !ensure_geometry()) return -1;
  const BoxRect* r = geometry_.find(node->serial);
  return r ? (r->clips ? 1 : 0) : -1;
}

// --- Where the characters of a text are (Range.getClientRects, caretPositionFromPoint)

uint32_t Page::first_piece(uint32_t node) {
  if (!text_indexed_) {
    text_first_.clear();
    for (uint64_t i = text_pieces_.count(); i > 0; --i) {
      TextPiece& t = text_pieces_[i - 1];
      const uint32_t* known = text_first_.find(t.node);
      t.next = known ? *known : kNoPiece;
      if (!text_first_.put(t.node, static_cast<uint32_t>(i - 1))) [[unlikely]] return kNoPiece;
    }
    text_indexed_ = true;
  }
  const uint32_t* first = text_first_.find(node);
  return first ? *first : kNoPiece;
}

bool Page::laid_out_text(const dom::Node* text, bool first_space, ArrayView<uint32_t> places, NodeText* out) {
  const dom::Node* around = text->parent && !text->parent->is_element() ? text->parent->shadow_host : text->parent;
  if (!around || !computed_style(around, &out->style)) return false;
  return layout::collapse_text(out->style, text->data.view(), first_space, places, &out->text);
}

// How far the first `bytes` bytes of a piece reach, from the side it starts at.
double Page::advance_in(layout::FontMeasurer& measurer, const NodeText& text, const TextPiece& piece, uint64_t bytes) {
  if (bytes == 0) return 0;
  if (bytes >= piece.length) return piece.box.width;
  StringView part;
  if (!text.text.view().try_substr(piece.offset, bytes, &part)) [[unlikely]] return piece.box.width;   // (the text changed since)
  const layout::LayoutUnit width = piece.right_to_left || piece.join_before ? measurer.run_width(text.style, part, {piece.right_to_left, piece.join_before, piece.right_to_left})
                                                                            : measurer.width(text.style, part);
  const double px = static_cast<double>(width.to_px100()) / 100.0;
  return px < piece.box.width ? px : piece.box.width;
}

bool Page::text_boxes(dom::Node* text, uint32_t from, uint32_t to, List<NodeBox>* out) {
  out->clear();
  if (!text || !text->is_text() || !dom::is_connected(text) || !layout_fonts_ || !ensure_geometry()) return true;
  if (geometry_scrolled_ || geometry_fonts_ || text->serial > geometry_serials_) refresh_geometry(true);   // (see node_rect)
  uint32_t i = first_piece(text->serial);
  if (i == kNoPiece) return true;
  uint32_t places[2] = {from, to < from ? from : to};
  NodeText laid_out(allocator_);
  if (!laid_out_text(text, text_pieces_[i].first_space, ArrayView<uint32_t>(places, 2), &laid_out)) return false;
  layout::FontMeasurer measurer(*layout_fonts_, &style_cache_);
  const bool caret = from >= to;
  for (; i != kNoPiece; i = text_pieces_[i].next) {
    const TextPiece& p = text_pieces_[i];
    const uint32_t end = p.offset + p.length;
    uint32_t a = places[0] > p.offset ? places[0] : p.offset, b = places[1] < end ? places[1] : end;
    if (caret) {   // (the first piece that does not end before it; after the last one: at the end of that)
      if (places[0] > end && p.next != kNoPiece) continue;
      a = b = a < end ? a : end;
    } else if (a >= b) {
      continue;
    }
    const double left = advance_in(measurer, laid_out, p, a - p.offset), right = caret ? left : advance_in(measurer, laid_out, p, b - p.offset);
    NodeBox box = bounds_of(p.place, {p.right_to_left ? p.box.x + p.box.width - right : p.box.x + left, p.box.y, right - left, p.box.height});
    const paint::ScrollOffset window = p.window ? window_scroll() : paint::ScrollOffset();
    box.x += window.x, box.y += window.y;
    if (!out->push_back(box)) [[unlikely]] return false;
    if (caret) break;
  }
  return true;
}

bool Page::text_at_point(double x, double y, dom::Node** text, uint32_t* at) {
  if (!(x >= 0) || !(y >= 0) || x >= media_.width || y >= media_.height || !layout_fonts_ || !ensure_geometry(true)) return false;
  List<uint32_t> serials(allocator_);
  const paint::ScrollOffset window = window_scroll();
  if (!hit_map_.nodes_at(static_cast<int32_t>(x) + window.x, static_cast<int32_t>(y) + window.y, &serials, window) || serials.empty() || dom::frame_tag_of(serials[0])) return false;
  const dom::Node* in = doc_.by_serial(serials[0]);
  if (!in || dom::is_listed_control(in)) return false;
  // the piece of text in it that is nearest: first by its line, then along it
  const TextPiece* best = nullptr;
  double best_x = 0, best_dx = 0, best_dy = 0;
  uint32_t last = 0;
  bool inside = false;
  for (const TextPiece& p : text_pieces_.view()) {
    if (p.node != last) {
      const dom::Node* n = doc_.by_serial(p.node);
      inside = n && n->is_text() && dom::contains(in, n);
      last = p.node;
    }
    if (!inside) continue;
    double px = x + (p.window ? 0 : window.x), py = y + (p.window ? 0 : window.y);
    if (paint::Affine back; p.place != 0) {
      if (!places_[p.place].invert(&back)) continue;
      const double page_x = x + window.x, page_y = y + window.y;
      px = back.x_of(page_x, page_y), py = back.y_of(page_x, page_y);
    }
    const auto outside = [](double v, double start, double size) { return v < start ? start - v : v > start + size ? v - start - size : 0.0; };
    const double dx = outside(px, p.box.x, p.box.width), dy = outside(py, p.box.y, p.box.height);
    if (best && (dy > best_dy || (dy == best_dy && dx >= best_dx))) continue;
    best = &p;
    best_x = px, best_dx = dx, best_dy = dy;
  }
  if (!best) return false;
  dom::Node* node = doc_.by_serial(best->node);
  const StringView source = node->data.view();
  List<uint32_t> starts(allocator_), places(allocator_);   // of the characters in the node's text, and in the text as it is laid out
  for (uint64_t i = 0; i <= source.size(); ++i)
    if (i == source.size() || (static_cast<uint8_t>(source[i]) & 0xC0) != 0x80)
      if (!starts.push_back(static_cast<uint32_t>(i)) || !places.push_back(static_cast<uint32_t>(i))) [[unlikely]] return false;
  const uint32_t first = first_piece(best->node);
  NodeText laid_out(allocator_);
  if (first == kNoPiece || !laid_out_text(node, text_pieces_[first].first_space, places.view(), &laid_out)) return false;
  layout::FontMeasurer measurer(*layout_fonts_, &style_cache_);
  const double along = best->right_to_left ? best->box.x + best->box.width - best_x : best_x - best->box.x;
  uint64_t low = 0, high = places.count() - 1;   // the characters of the piece
  while (low < high && places[low] < best->offset) ++low;
  while (high > low && places[high] > best->offset + best->length) --high;
  while (high - low > 1) {   // places[low] is left of the point, places[high] is not (or they are the ends)
    const uint64_t middle = low + (high - low) / 2;
    if (advance_in(measurer, laid_out, *best, places[middle] - best->offset) <= along) low = middle;
    else high = middle;
  }
  const double before = advance_in(measurer, laid_out, *best, places[low] - best->offset), behind = advance_in(measurer, laid_out, *best, places[high] - best->offset);
  *text = node;
  *at = starts[along - before < behind - along ? low : high];
  return true;
}

bool Page::control_at_point(double x, double y, ControlPlace* out) {
  if (!(x >= 0) || !(y >= 0) || x >= media_.width || y >= media_.height || !layout_fonts_ || !ensure_geometry(true)) return false;
  List<uint32_t> serials(allocator_);
  const paint::ScrollOffset window = window_scroll();
  if (!hit_map_.nodes_at(static_cast<int32_t>(x) + window.x, static_cast<int32_t>(y) + window.y, &serials, window) || serials.empty() || dom::frame_tag_of(serials[0])) return false;
  dom::Node* in = doc_.by_serial(serials[0]);
  if (!in || !in->is_element() || !dom::is_listed_control(in) || !in->parent) return false;
  out->control = in;
  uint32_t at = 0;
  layout::BoxId box;
  if (text_control_of(in) != in || !text_place(in, x + window.x, y + window.y, &at) || !laid_out_control(in, &box)) return !in->is_tag("button") && !in->is_tag("fieldset") && !in->is_tag("output");
  String text(allocator_);
  if (in->is_tag("input") && dom::is_date_type(dom::input_type(in))) (void)dom::date_shown(in, &text);
  else dom::get_value(in, &text);
  out->typed_in = true;
  out->at = 0;
  for (uint32_t i = 0; i < at && i < text.size(); ++i) {
    const uint8_t c = static_cast<uint8_t>(text[i]);
    out->at += (c & 0xC0) != 0x80;
    out->at += c >= 0xF0;   // (two units)
  }
  layout::FontMeasurer measurer(*layout_fonts_, &style_cache_);
  paint::CaretPlace place;
  const BoxRect* rect = geometry_.find(in->serial);
  if (!rect || !paint::place_of(kept_.tree, box, in, measurer, at, &place)) return true;
  double px = rect->x + static_cast<double>(place.x.to_px100()) / 100.0, py = rect->y + static_cast<double>(place.y.to_px100()) / 100.0;
  if (rect->place != 0) {
    const double there = places_[rect->place].x_of(px, py);
    py = places_[rect->place].y_of(px, py);
    px = there;
  }
  out->x = px - (rect->window ? 0 : window.x);
  out->y = py - (rect->window ? 0 : window.y);
  out->height = static_cast<double>(place.height.to_px100()) / 100.0;
  return true;
}

bool Page::elements_at_point(double x, double y, List<dom::Node*>* out) {
  out->clear();
  if (!(x >= 0) || !(y >= 0) || x >= media_.width || y >= media_.height || !ensure_geometry(true)) return false;   // (NaN is outside too)
  List<uint32_t> serials(allocator_);
  const paint::ScrollOffset window = window_scroll();
  if (!hit_map_.nodes_at(static_cast<int32_t>(x) + window.x, static_cast<int32_t>(y) + window.y, &serials, window)) return false;
  auto add = [&](dom::Node* n) {
    for (dom::Node* had : out->view())
      if (had == n) return true;
    return out->push_back(n);
  };
  for (const uint32_t serial : serials.view()) {
    if (dom::frame_tag_of(serial)) continue;   // (a frame's own page: its iframe element answers here, from its own op further down)
    dom::Node* n = doc_.by_serial(serial);
    if (n && n->type == dom::NodeType::Text) n = n->parent;   // (a text answers for the element it is in)
    if (!n || !n->is_element() || !dom::is_connected(n)) continue;   // (removed since the picture was painted)
    if (n->is_tag("svg")) {   // (its shapes are in front of it)
      const BoxRect* box = geometry_.find(n->serial);
      double inside_x, inside_y;
      List<uint32_t> shapes(allocator_);
      if (box && box->content_width > 0 && box->content_height > 0 && place_in_box(n->serial, x + window.x, y + window.y, &inside_x, &inside_y) &&
          !objects_.elements_in_svg(doc_, n->serial, (inside_x - box->content_left) / box->content_width, (inside_y - box->content_top) / box->content_height, this, &shapes)) [[unlikely]] return false;
      for (const uint32_t shape : shapes)
        if (dom::Node* e = doc_.by_serial(shape); e && !add(e)) [[unlikely]] return false;
    }
    if (!add(n)) return false;
  }
  if (dom::Node* root = doc_.document_element())   // (the root's box is the canvas: it has no op of its own, but is under every point of the viewport)
    if (!add(root)) return false;
  return true;
}

void Page::set_scroll(paint::ScrollOffset to) {
  to.x = to.x < 0 && to.x < extent_left_ ? extent_left_ : to.x;
  to.y = to.y < 0 ? 0 : to.y;
  if (to == scroll_) {
    if (bindings_ && window_scroll() != to) bindings_->set_scroll(to.x, to.y);   // (a script wanted to go further than the page does)
    return;
  }
  scroll_ = to;
  if (page_sticks_) scroll_dirty_ = geometry_scrolled_ = true;   // (the boxes that stick to the window are elsewhere on the page now)
  if (!parent_) look_for_lazy();
  if (!bindings_) return;
  bindings_->set_scroll(to.x, to.y);
  EventInit bubbling;
  bubbling.cancelable = false;
  bindings_->dispatch(doc_.root(), "scroll", bubbling);
  bindings_->call_hook("__io_run", nullptr, 0);
  flush_errors();
}

// The place the page should be scrolled to: the fragment of the address (an element with that id, or an <a name>; "" and "top" are the top), or the
// element scrollIntoView() was called on. Worked out from the layout just made.
void Page::fetch_css_images(const paint::DisplayList& list) {
  for (uint64_t i = 0; i < list.count(); ++i) {
    const paint::Op& op = list.op(i);
    if ((op.kind == paint::OpKind::Image || op.kind == paint::OpKind::PushMask) && dom::frame_tag_of(op.node) == 0) objects_.want_css_image(list.text(op));
  }
  objects_.fetch_css_images(object_environment(), base_address());
}

font::FontSet* Page::canvas_fonts() {
  if (layout_fonts_ && !layout_fonts_->use_web_fonts(web_fonts_.list())) [[unlikely]] note_error("Out of memory taking up the page's fonts");
  return layout_fonts_;
}

void Page::want_glyphs(font::FontHandle font, StringView text) {
  if (web_fonts_.list() && layout_fonts_ && !layout_fonts_->find_wanted(font, text, &canvas_wanted_)) [[unlikely]] note_error("Out of memory looking for the page's fonts");
}

bool Page::load_wanted_fonts(const paint::DisplayList& list, font::FontSet& fonts) {
  if (!web_fonts_.list()) return false;
  List<font::FontHandle> handles(allocator_);
  bool ok = true;
  for (uint32_t i = 0; i < list.font_count(); ++i) {
    ok = handles.push_back(fonts.match(list.font_spec(i).query())) && ok;
  }
  List<uint32_t> wanted(allocator_);
  for (const uint32_t face : canvas_wanted_.view()) ok = wanted.push_back(face) && ok;
  canvas_wanted_.clear();
  for (uint64_t i = 0; i < list.count() && ok; ++i) {
    const paint::Op& op = list.op(i);
    if (op.kind == paint::OpKind::Text && dom::frame_tag_of(op.node) == 0 && op.font < handles.count()) ok = fonts.find_wanted(handles[op.font], list.text(op), &wanted);
  }
  class Source final : public IFontSource {
   public:
    explicit Source(Page& page) : page_(page) {}
    void prefetch_font(StringView address) override { page_.env_.prefetch(address); }
    bool fetch_font(StringView address, uint64_t limit, ByteBuffer* out) override { return page_.sw_fetch_bytes(address, "font", limit, out); }

   private:
    Page& page_;
  } source(*this);
  bool changed = false;
  if (!ok || !web_fonts_.load(wanted.view(), source, &changed)) [[unlikely]] {
    note_error("Out of memory loading the page's fonts");
    return false;
  }
  return changed;
}

bool Page::font_face_set(uint32_t index, StringView family, StringView descriptors, StringView sources) {
  String css(allocator_);
  StyleSheet sheet(allocator_);
  FontFace face;
  if (!css.append("@font-face{font-family:f;src:local(f);") || !css.append(descriptors) || !css.push_back('}') || !sheet.parse(css.view()) || !sheet.font_face(0, &face) ||
      !web_fonts_.set_script_face(index, family, face, sources, base_address())) [[unlikely]] return false;
  fonts_dirty_ = geometry_fonts_ = true;
  return true;
}

bool Page::font_face_remove(uint32_t index) {
  if (!web_fonts_.remove_script_face(index)) [[unlikely]] return false;
  fonts_dirty_ = geometry_fonts_ = true;
  return true;
}

int Page::font_source_state(StringView source) {
  String address(allocator_);
  return PageFonts::absolute(allocator_, base_address(), source, &address) ? static_cast<int>(web_fonts_.state(address.view())) : 2;
}

bool Page::font_source_store(StringView source, ConstByteView bytes) {
  if (source.empty()) return static_cast<bool>(font::load_web_font(allocator_, bytes, PageFonts::kMaxFileBytes));
  String address(allocator_);
  if (!PageFonts::absolute(allocator_, base_address(), source, &address)) return false;
  const SharedPointer<const font::WebFontList> before = web_fonts_.list();
  const bool usable = web_fonts_.store(address.view(), bytes);
  if (web_fonts_.list().get() != before.get()) fonts_dirty_ = geometry_fonts_ = true;
  return usable;
}

SharedPointer<const paint::IGroupEffect> Page::group_effect(uint32_t node, const Style& style, const paint::EffectBoxes& boxes, const paint::IRect& drawn) {
  const dom::Node* element = doc_.by_serial(node);
  if (!element) return {};
  return objects_.group_effect(element, style, style_cache_, boxes, drawn, this, object_environment(), base_address());
}

// Of a page nobody looks at, a worker's: no picture is made that would load the fonts its canvases drew text with.
void Page::load_canvas_fonts() {
  if (canvas_wanted_.empty()) return;
  if (layout_fonts_ && layout_fonts_->use_web_fonts(web_fonts_.list())) (void)load_wanted_fonts(paint::DisplayList(allocator_), *layout_fonts_);
  canvas_wanted_.clear();
  tell_font_news();
}

void Page::tell_font_news() {
  List<uint32_t> asked(allocator_);
  web_fonts_.take_asked(&asked);
  if (fonts_told_ && asked.count() == 0 && fonts_news_.get() == web_fonts_.list().get()) return;
  fonts_told_ = true;
  fonts_news_ = web_fonts_.list();
  if (!bindings_) return;
  String numbers(allocator_);
  for (const uint32_t index : asked.view()) {
    if (!numbers.empty()) numbers.push_back(',');
    numbers.append_uint(index);
  }
  const DomBindings::HookArg arg = DomBindings::HookArg::of(numbers.view());
  bindings_->call_hook("__font_news", &arg, 1);
  flush_errors();
}

// :target is the element the fragment of the address names.
void Page::mark_target(dom::Node* target) {
  dom::Node* old = target_node_ ? doc_.by_serial(target_node_) : nullptr;
  if (old == target) return;
  if (old) {
    old->ui_state &= static_cast<uint8_t>(~dom::kUiTarget);
    doc_.touch_at(old, true);
  }
  if (target) {
    target->ui_state |= dom::kUiTarget;
    doc_.touch_at(target, true);
  }
  target_node_ = target ? target->serial : 0;
}

void Page::find_scroll_target() {
  dom::Node* target = nullptr;
  bool top = false;
  if (scroll_node_) {
    target = doc_.by_serial(scroll_node_);
  } else if (fragment_pending_) {
    const uint64_t at = address_.view().find('#');
    String name(allocator_);
    if (at != StringView::npos) {
      const StringView raw = address_.view().substr(at + 1);
      for (uint64_t i = 0; i < raw.size(); ++i) {   // (percent escapes are undone)
        auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
        if (raw[i] == '%' && i + 2 < raw.size() + 0 && hex(raw[i + 1]) >= 0 && hex(raw[i + 2]) >= 0) {
          name.push_back(static_cast<char>(hex(raw[i + 1]) * 16 + hex(raw[i + 2])));
          i += 2;
        } else {
          name.push_back(raw[i]);
        }
      }
    }
    if (name.empty() || name.view().equals_ignore_case("top")) top = true;
    if (!name.empty()) {
      target = doc_.element_by_id(name.view());
      for (dom::Node* n = doc_.root(); !target && n; n = dom::next_in_tree(n, doc_.root())) {
        StringView value;
        if (n->is_tag("a") && dom::get_attribute(n, "name", &value) && value.equals(name.view())) target = n;
      }
      if (target) top = false;
    }
    mark_target(target);
  }
  fragment_pending_ = false;
  scroll_node_ = 0;
  scroll_target_ = target ? target->serial : 0;
  scroll_target_top_ = !target && top;
}

// The page itself goes to it, once the boxes it is in have scrolled.
void Page::resolve_scroll_target() {
  const BoxRect* r = scroll_target_ ? geometry_.find(scroll_target_) : nullptr;
  const auto shown_at = [this](const BoxRect& box) { return bounds_of(box.place, {box.x, box.y, box.width, box.height}); };
  paint::ScrollOffset to = scroll_asked_ ? scroll_request_ : scroll_;
  const auto whole = [](double v) { return v < 0 ? 0 : v > 100000000 ? 100000000 : static_cast<int32_t>(v); };
  // Just far enough for a box to show, in one direction: to its start when it is larger than the window.
  const auto nearest = [&](double start, double size, int32_t shown, int32_t* at) {
    if (start < *at || size > shown) *at = whole(start);
    else if (start + size > static_cast<double>(*at) + shown) *at = whole(start + size - shown + 0.999);
  };
  const auto sideways = [&](const NodeBox& box) {
    if (extent_left_ < 0) {   // (from right to left: the same from where the page starts)
      double x = box.x - extent_left_;
      to.x -= extent_left_;
      nearest(x, box.width, media_.width, &to.x);
      to.x += extent_left_;
      to.x = to.x > 0 ? 0 : to.x;
    } else if (extent_w_ > media_.width) {
      nearest(box.x, box.width, media_.width, &to.x);
    }
  };
  if (scroll_target_top_) to = paint::ScrollOffset(), scroll_asked_ = true;
  else if (r && !r->window) {
    const NodeBox box = shown_at(*r);
    to.y = whole(box.y + 0.5);
    sideways(box);
    scroll_asked_ = true;
  }
  if (const BoxRect* shown = reveal_node_ ? geometry_.find(reveal_node_) : nullptr; shown && !shown->window) {
    const NodeBox box = shown_at(*shown);
    const paint::ScrollOffset before = to;
    nearest(box.y, box.height, media_.height, &to.y);
    sideways(box);
    scroll_asked_ = scroll_asked_ || to != before;
  }
  scroll_request_ = to;
  scroll_target_ = reveal_node_ = 0;
  scroll_target_top_ = false;
}

// --- Picture-in-Picture ------------------------------------------------------------------------------------------------------------

dom::Node* Page::pip_element() { return pip_serial_ ? doc_.by_serial(pip_serial_) : nullptr; }

int Page::pip_request(dom::Node* video, uint32_t* width, uint32_t* height) {
  if (!video || !video->is_tag("video") || !env_.pip_supported()) return 1;
  if (dom::has_attribute(video, "disablepictureinpicture")) return 3;
  PageObjects::VideoState st;
  objects_.video_state(video->serial, &st);
  if (!st.known || st.ready_state == 0 || !dom::is_connected(video)) return 2;
  uint32_t w = st.width ? st.width : 320, h = st.height ? st.height : 180;
  if (w > 320) {   // (a small window: at most 320 pixels wide)
    h = static_cast<uint32_t>(uint64_t{h} * 320 / w);
    w = 320;
  }
  if (h == 0) h = 1;
  if (pip_serial_ != 0 && pip_serial_ != video->serial) {   // one window: the video that was in it leaves
    pip_serial_ = 0;
    env_.close_pip();
  }
  if (pip_serial_ != video->serial && !env_.open_pip(video->serial, w, h, objects_)) return 1;
  pip_serial_ = video->serial;
  objects_.set_pip(video->serial);
  *width = w;
  *height = h;
  return 0;
}

void Page::pip_exit() {
  if (pip_serial_ == 0) return;
  pip_serial_ = 0;
  objects_.set_pip(0);
  env_.close_pip();
}

void Page::pip_left() {
  if (pip_serial_ == 0) return;
  pip_serial_ = 0;
  objects_.set_pip(0);
  if (bindings_) bindings_->call_hook("__pip_left", nullptr, 0);
}

void Page::pip_resized(uint32_t width, uint32_t height) {
  if (pip_serial_ == 0 || !bindings_) return;
  const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(static_cast<double>(width)), DomBindings::HookArg::of(static_cast<double>(height))};
  bindings_->call_hook("__pip_resized", args, 2);
}

// --- Fullscreen --------------------------------------------------------------------------------------------------------------------

dom::Node* Page::fullscreen_element() {
  while (!fullscreen_stack_.empty()) {
    dom::Node* n = doc_.by_serial(fullscreen_stack_[fullscreen_stack_.count() - 1]);
    if (n && dom::is_connected(n)) return n;
    break;   // (a removed element: prune_fullscreen() deals with it)
  }
  return nullptr;
}

// `fullscreenchange` at an element (the page's script hears it as for its own requests).
void Page::fire_fullscreen_change(dom::Node* target) {
  if (!bindings_ || !target) return;
  const DomBindings::HookArg args[1] = {DomBindings::HookArg::of(target)};
  bindings_->call_hook("__fs_fire", args, 1);
}

void Page::sync_fullscreen_media() {
  const bool on = !fullscreen_stack_.empty();
  if (media_.fullscreen == on) return;
  media_.fullscreen = on;
  doc_.touch();
  if (bindings_) bindings_->media_changed();   // (display-mode: no resize event: the window's size change brings that)
}

void Page::clear_fullscreen() {
  for (uint64_t i = 0; i < fullscreen_stack_.count(); ++i)
    if (dom::Node* n = doc_.by_serial(fullscreen_stack_[i])) n->form_state &= static_cast<uint16_t>(~dom::kFormFullscreen);
  fullscreen_stack_.clear();
  doc_.touch();
  sync_fullscreen_media();
}

bool Page::fullscreen_request(dom::Node* element) {
  if (!element || !element->is_element() || !dom::is_connected(element) || !env_.fullscreen_supported()) return false;
  if (dom::Node* top = fullscreen_element()) {
    if (top == element) return true;
    bool inside = false;   // (only an element inside the fullscreen one can go fullscreen as well)
    for (dom::Node* n = element->parent; n && !inside; n = n->parent) inside = n == top;
    if (!inside) return false;
  } else if (!env_.set_fullscreen(true)) {
    return false;
  }
  if (!fullscreen_stack_.push_back(element->serial)) [[unlikely]] return false;
  element->form_state |= dom::kFormFullscreen;
  doc_.touch();
  sync_fullscreen_media();
  return true;
}

// exitFullscreen(): the innermost element goes back; the window when it was the last.
void Page::fullscreen_exit() {
  if (fullscreen_stack_.empty()) return;
  if (dom::Node* n = doc_.by_serial(fullscreen_stack_[fullscreen_stack_.count() - 1])) n->form_state &= static_cast<uint16_t>(~dom::kFormFullscreen);
  fullscreen_stack_.remove_at(fullscreen_stack_.count() - 1);
  doc_.touch();
  if (fullscreen_stack_.empty()) env_.set_fullscreen(false);
  sync_fullscreen_media();
}

// The window left fullscreen by itself (Escape): every element goes back.
void Page::fullscreen_left() {
  if (fullscreen_stack_.empty()) return;
  dom::Node* top = doc_.by_serial(fullscreen_stack_[fullscreen_stack_.count() - 1]);
  clear_fullscreen();
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page) frames_[i]->page->fullscreen_left();
  if (bindings_) {
    const DomBindings::HookArg args[1] = {top && dom::is_connected(top) ? DomBindings::HookArg::of(top) : DomBindings::HookArg::null()};
    bindings_->call_hook("__fs_left", args, 1);
  }
}

void Page::prune_fullscreen() {
  if (fullscreen_stack_.empty()) return;
  dom::Node* gone = nullptr;
  bool changed = false;
  for (uint64_t i = fullscreen_stack_.count(); i-- > 0;) {
    dom::Node* n = doc_.by_serial(fullscreen_stack_[i]);
    if (n && dom::is_connected(n)) continue;
    if (n) n->form_state &= static_cast<uint16_t>(~dom::kFormFullscreen);
    gone = n;
    fullscreen_stack_.remove_at(i);
    changed = true;
  }
  if (!changed) return;
  if (fullscreen_stack_.empty()) env_.set_fullscreen(false);
  doc_.touch();
  sync_fullscreen_media();
  if (bindings_) {
    (void)gone;
    const DomBindings::HookArg args[1] = {DomBindings::HookArg::null()};
    bindings_->call_hook("__fs_left", args, 1);   // (the element is out of the document: the event goes to the document)
  }
}

// May the page in this <iframe> use the Fullscreen API? (allowfullscreen, or allow="fullscreen".)
bool Page::frame_allows_fullscreen(uint32_t frame_serial) {
  dom::Node* f = doc_.by_serial(frame_serial);
  if (!f) return false;
  StringView allow;
  return dom::has_attribute(f, "allowfullscreen") || (dom::get_attribute(f, "allow", &allow) && allow.contains("fullscreen"));
}

void Page::scroll_to(int32_t x, int32_t y) {
  scroll_request_ = {x, y};
  scroll_asked_ = true;
  if (page_sticks_) geometry_scrolled_ = true;   // (what the script measures next has the sticky boxes where they will be)
  env_.scroll_to(x, y);
}

bool Page::page_extent(int32_t* width, int32_t* height, int32_t* left) {
  if (!ensure_geometry()) return false;
  if (geometry_version_ != doc_.version()) refresh_geometry(true);   // (what was just added may be what the script scrolls to)
  *width = extent_w_;
  *left = extent_left_;
  *height = extent_h_;
  return true;
}

void Page::set_hash(StringView hash) {
  String base(allocator_), before(allocator_);
  before.assign(address_.view());
  const uint64_t at = address_.view().find('#');
  base.assign(at == StringView::npos ? address_.view() : address_.view().first(at));
  if (hash.size() > 1) base.append(hash);
  if (hash.size() > 1) fragment_pending_ = true;
  mark_target(hash.size() > 1 ? doc_.element_by_id(hash.substr(1)) : nullptr);   // (at once: scripts and style rules see :target before the page is drawn)
  if (base.view().equals(before.view())) {
    env_.set_hash(hash);
    return;
  }
  address_.assign(base.view());
  env_.set_hash(hash);
  if (bindings_) {   // hashchange comes as a task of its own, after the script that changed the fragment has finished
    const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(before.view()), DomBindings::HookArg::of(address_.view())};
    bindings_->call_hook("__nav_fragment", args, 2);
    bindings_->schedule_hook("__fire_hashchange", args, 2);
  }
}

void Page::push_state(StringView address, StringView state_json, bool has_state, bool replace) {
  address_.assign(address);
  state_json_.assign(state_json);
  has_state_ = has_state;
  env_.push_state(address, state_json, has_state, replace);
}

bool Page::history_state(String* json) {
  if (!has_state_) return false;
  json->assign(state_json_.view());
  return true;
}

void Page::set_history_state(StringView json, bool has_state) {
  state_json_.assign(json);
  has_state_ = has_state;
}

void Page::traverse(StringView address, StringView state_json, bool has_state) {
  String before(allocator_);
  before.assign(address_.view());
  address_.assign(address);
  state_json_.assign(state_json);
  has_state_ = has_state;
  if (!bindings_) return;
  {
    const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(before.view()), DomBindings::HookArg::of(address)};
    bindings_->call_hook("__nav_traversed", args, 2);
  }
  bindings_->call_hook("__fire_popstate", nullptr, 0);
  const StringView old_hash = before.view().find('#') == StringView::npos ? StringView() : before.view().substr(before.view().find('#'));
  const StringView new_hash = address.find('#') == StringView::npos ? StringView() : address.substr(address.find('#'));
  const StringView old_base = before.view().find('#') == StringView::npos ? before.view() : before.view().first(before.view().find('#'));
  const StringView new_base = address.find('#') == StringView::npos ? address : address.first(address.find('#'));
  if (old_base.equals(new_base) && !old_hash.equals(new_hash)) {
    const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(before.view()), DomBindings::HookArg::of(address)};
    bindings_->call_hook("__fire_hashchange", args, 2);
  }
  flush_errors();
}

dom::Document* Page::parse_document(StringView html) {
  UniquePointer<dom::Document> d = UniquePointer<dom::Document>::make(allocator_, allocator_);
  if (!d || !dom::build_document(*d, html, nullptr)) return nullptr;
  dom::Document* raw = d.get();
  if (!extra_documents_.push_back(util::move(d))) [[unlikely]] return nullptr;
  return raw;
}

bool Page::compile_handler(StringView code, script::Value* function) {
  String source(allocator_);
  source.append("(function(event) {\n");
  source.append(code);
  source.append("\n})");
  return compile_function(source.view(), function);
}

bool Page::compile_function(StringView source, script::Value* function) {
  if (!engine_) [[unlikely]] return false;
  String error(allocator_);
  if (engine_->evaluate(source, &error, function)) return true;
  console(3, error.view());
  note_error(error.view());
  return false;
}


// --- Forms -----------------------------------------------------------------------------------------------------------------------

// The open modal dialog (the first), or nullptr.
dom::Node* Page::modal_dialog() {
  for (uint32_t serial = 1; serial <= doc_.node_count(); ++serial) {
    dom::Node* d = doc_.by_serial(serial);
    if (d && d->is_tag("dialog") && (d->form_state & dom::kFormModal) && dom::has_attribute(d, "open") && dom::is_connected(d)) return d;
  }
  return nullptr;
}

void Page::show_dialog(dom::Node* dialog, bool modal) {
  if (!dialog->is_tag("dialog") || dom::has_attribute(dialog, "open")) return;
  dom::set_attribute(dialog, "open", "");
  if (modal) dialog->form_state |= dom::kFormModal;
  else dialog->form_state &= static_cast<uint16_t>(~dom::kFormModal);
  dom::Node* target = nullptr;
  for (dom::Node* d = dialog->first_child; d && !target; d = dom::next_in_tree(d, dialog))
    if (d->is_element() && dom::is_focusable(d) && (dom::has_attribute(d, "autofocus") || !target)) target = d;
  if (modal || target) set_focus(target);
  doc_.touch();
}

void Page::close_dialog_text(dom::Node* dialog, StringView value) {
  if (!dialog->is_tag("dialog") || !dom::has_attribute(dialog, "open")) return;
  dom::remove_attribute(dialog, "open");
  dialog->form_state &= static_cast<uint16_t>(~dom::kFormModal);
  if (!value.empty()) dialog->data.assign(value);
  if (dom::Node* f = focused())
    if (dom::contains(dialog, f)) set_focus(nullptr);
  doc_.touch();
  fire(dialog, "close", false);
  flush_errors();
}

void Page::close_dialog(dom::Node* dialog, const char* return_value) { close_dialog_text(dialog, return_value ? StringView(return_value) : StringView()); }

void Page::toggle_details(dom::Node* details) {
  const bool opening = !dom::has_attribute(details, "open");
  if (opening) {
    StringView name;
    if (dom::get_attribute(details, "name", &name) && !name.empty()) {   // (details of one group: one is open)
      for (uint32_t serial = 1; serial <= doc_.node_count(); ++serial) {
        dom::Node* d = doc_.by_serial(serial);
        StringView other;
        if (d && d != details && d->is_tag("details") && dom::has_attribute(d, "open") && dom::get_attribute(d, "name", &other) && other.equals(name)) {
          dom::remove_attribute(d, "open");
          fire(d, "toggle", false);
        }
      }
    }
    dom::set_attribute(details, "open", "");
  } else {
    dom::remove_attribute(details, "open");
  }
  doc_.touch();
  fire(details, "toggle", false);
  flush_errors();
}

// Text pasted into a field: one line for a single-line field, filtered for a number field.
void Page::paste_text(dom::Node* control, StringView text) {
  String clean(allocator_);
  const dom::InputType t = control->is_tag("input") ? dom::input_type(control) : dom::InputType::Text;
  for (uint64_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (c == '\r') continue;
    if (c == '\n' && !control->is_tag("textarea")) c = ' ';
    if (static_cast<uint8_t>(c) < 32 && c != '\n') continue;
    if (c == 127) continue;
    if (t == dom::InputType::Number && !((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == 'e' || c == 'E')) continue;
    clean.push_back(c);
  }
  if (!clean.empty() && dom::replace_selection(control, clean.view(), true)) input_changed(control, false);
}

void Page::flush_errors() {
  if (bindings_ && bindings_->errors()) {
    String text(allocator_);
    bindings_->take_error(&text);
    note_error(text.view());
  }
}

// Fires an event at a node for the scripts; false if a listener cancelled it. (Without scripts nothing listens.)
bool Page::fire(dom::Node* target, StringView type, bool bubbles, bool cancelable, dom::Node* submitter) {
  if (!bindings_) return true;
  EventInit init;
  init.bubbles = bubbles;
  init.cancelable = cancelable;
  init.submitter = submitter;
  return bindings_->dispatch(target, type, init);
}

bool Page::custom_error(void* context, const dom::Node* control) {
  Page* page = static_cast<Page*>(context);
  return page->bindings_ && page->bindings_->custom_validity(control, nullptr);
}

dom::Node* Page::focused() {
  if (!focus_) return nullptr;
  dom::Node* n = doc_.by_serial(focus_);
  if (n && dom::is_connected(n) && dom::is_focusable(n)) return n;
  focus_ = 0;
  return nullptr;
}

bool Page::has_controls() {
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page && frames_[i]->page->has_controls()) return true;
  if (controls_version_ == doc_.version()) return controls_cached_;
  controls_version_ = doc_.version();
  controls_cached_ = false;
  for (const dom::Node* n = doc_.root(); n && !controls_cached_; n = dom::next_in_tree(n, doc_.root()))
    controls_cached_ = n->is_element() && dom::is_focusable(n);
  return controls_cached_;
}

void Page::set_focus(dom::Node* control) {
  dom::Node* next = control && dom::is_focusable(control) ? control : nullptr;
  dom::Node* old = focused();
  if (next == old) return;
  if (old) {
    old->form_state &= static_cast<uint16_t>(~(dom::kFormFocused | dom::kFormFocusRing));
    if (open_select_ == old->serial) open_select_ = 0;
    if (picker_.open_for() == old->serial) picker_.close();
    if (colors_.open_for() == old->serial) colors_.close();
    String now(allocator_);
    dom::get_value(old, &now);
    const bool changed = !now.view().equals(focus_value_.view());
    focus_ = 0;
    if (changed) fire(old, "change", true);
    fire(old, "blur", false);
    fire(old, "focusout", true);
  }
  if (next) {
    next->caret = next->anchor = 0xFFFF;
    next->form_state |= static_cast<uint16_t>(dom::kFormFocused | (keys_used_ ? dom::kFormFocusRing : 0));
    focus_ = next->serial;
    dom::get_value(next, &focus_value_);
    fire(next, "focus", false);
    fire(next, "focusin", true);
  }
  doc_.touch();
  flush_errors();
}

// The value of a control changed: `input` fires, and `change` too when the user has finished (a box checked, an item chosen, Enter pressed).
void Page::input_changed(dom::Node* control, bool final_change) {
  if (invalid_node_) {
    invalid_node_ = 0;
    invalid_text_.clear();
  }
  fire(control, "input", true);
  if (final_change) {
    fire(control, "change", true);
    dom::get_value(control, &focus_value_);
  }
  doc_.touch();
}

void Page::toggle_list(dom::Node* select) {
  open_select_ = open_select_ == select->serial ? 0 : select->serial;
  doc_.touch();
}

bool Page::toggle_picker(dom::Node* field) {
  if (!field->is_tag("input") || !dom::is_date_type(dom::input_type(field)) || dom::is_disabled(field) || dom::is_read_only(field)) return false;
  if (picker_.open_for() == field->serial) picker_.close();
  else picker_.open(field, static_cast<int64_t>(env_.now_ms()));
  doc_.touch();
  return true;
}

void Page::show_picker(dom::Node* control) {
  if (control->is_tag("select")) {
    if (dom::select_is_list(control)) return;
    set_focus(control);
    if (open_select_ != control->serial) toggle_list(control);
    return;
  }
  if (!control->is_tag("input")) return;
  if (dom::input_type(control) == dom::InputType::File) return env_.pick_file(control->serial, dom::has_attribute(control, "multiple"));
  if (dom::input_type(control) == dom::InputType::Color) {
    if (colors_.open_for() != control->serial) (void)toggle_colors(control);
    return;
  }
  if (!dom::is_date_type(dom::input_type(control))) return;
  set_focus(control);
  if (picker_.open_for() != control->serial) (void)toggle_picker(control);
}

bool Page::toggle_colors(dom::Node* field) {
  if (!field->is_tag("input") || dom::input_type(field) != dom::InputType::Color || dom::is_disabled(field)) return false;
  if (colors_.open_for() == field->serial) {
    ColorPanel::Outcome shut;
    shut.close = true;
    colors_did(shut);
    return true;
  }
  set_focus(field);
  if (focused() != field) return false;
  colors_.open(field);
  doc_.touch();
  return true;
}

void Page::colors_did(const ColorPanel::Outcome& outcome) {
  const uint32_t serial = colors_.open_for();
  dom::Node* field = doc_.by_serial(serial);
  if (field && outcome.changed && dom::set_value(field, colors_.value())) {
    field->form_state |= dom::kFormEdited;
    input_changed(field, false);
    field = doc_.by_serial(serial);
  }
  if (outcome.close && colors_.open_for() == serial) {
    colors_.close();
    String now(allocator_);
    if (field) dom::get_value(field, &now);
    if (field && focus_ == serial && !now.view().equals(focus_value_.view())) {
      focus_value_.assign(now.view());
      fire(field, "change", true);
    }
  }
  doc_.touch();
  flush_errors();
}

bool Page::colors_pointer(const PointerInput& input) {
  using Kind = PointerInput::Kind;
  if (!colors_.open_for() || input.kind == Kind::Leave || input.kind == Kind::Wheel) return false;
  if (input.kind == Kind::Down) colors_pressed_ = false;
  const int32_t x = colors_.in_window() ? input.x - scroll_.x : input.x, y = colors_.in_window() ? input.y - scroll_.y : input.y;
  if (colors_.dragging()) {
    if (input.kind == Kind::Move && (input.buttons & 1)) {
      const ColorPanel::Outcome did = colors_.drag(x);
      if (did.changed) colors_did(did);
      return true;
    }
    colors_.release();
    if (input.kind != Kind::Down) return true;
  }
  if (!in_picker(input.x, input.y)) return false;
  if (input.kind == Kind::Down && input.button == 0) {
    ColorPanel::Outcome did = colors_.press(x, y);
    did.close = false;   // (the click closes it: what is under the panel does not get that)
    colors_pressed_ = true;
    colors_did(did);
  }
  return true;
}

// --- The caret and the pointer

dom::Node* Page::text_control_of(dom::Node* node) {
  for (; node; node = node->parent) {
    if (!node->is_element()) continue;
    if (node->is_tag("textarea") || (node->is_tag("input") && dom::is_text_field(dom::input_type(node)))) return node;
    if (dom::is_listed_control(node) || node->is_tag("a")) return nullptr;
  }
  return nullptr;
}

bool Page::laid_out_control(const dom::Node* control, layout::BoxId* out) {
  if (!layout_fonts_ || kept_busy_ || !ensure_geometry()) return false;
  const auto holds = [&] { return kept_.placed && kept_.version == doc_.version() && kept_.styles == style_generation_ && kept_.media == media_; };
  if (!holds()) refresh_geometry(true, false);
  if (!holds()) return false;
  for (uint64_t i = 0; i < kept_.tree.count(); ++i) {
    const layout::Box& b = kept_.tree.box(static_cast<layout::BoxId>(i));
    if (b.node != control->serial || (b.look != layout::ControlLook::Field && b.look != layout::ControlLook::Area)) continue;
    *out = static_cast<layout::BoxId>(i);
    return true;
  }
  return false;
}

bool Page::text_place(const dom::Node* field, double x, double y, uint32_t* at) {
  layout::BoxId box;
  double inside_x, inside_y;
  if (!laid_out_control(field, &box) || !place_in_box(field->serial, x, y, &inside_x, &inside_y)) return false;
  const auto unit = [](double v) { return layout::LayoutUnit::from_px100(static_cast<int64_t>((v < -100000 ? -100000 : v > 100000 ? 100000 : v) * 100)); };
  layout::FontMeasurer measurer(*layout_fonts_, &style_cache_);
  return paint::caret_at(kept_.tree, box, field, measurer, unit(inside_x), unit(inside_y), at);
}

void Page::text_unit(const dom::Node* field, uint32_t at, uint32_t* from, uint32_t* to) {
  *from = *to = at;
  if (text_drag_.unit == 1) return;
  String text(allocator_);
  dom::get_value(field, &text);
  if (text_drag_.unit == 2 && !(field->is_tag("input") && dom::input_type(field) == dom::InputType::Password)) return dom::word_around(text.view(), at, from, to);   // (a password does not tell where its words end)
  while (*from > 0 && *from <= text.size() && text[*from - 1] != '\n') --*from;
  while (*to < text.size() && text[*to] != '\n') ++*to;
}

void Page::press_text(dom::Node* under, const PointerInput& input) {
  text_drag_.node = 0;
  dom::Node* field = text_control_of(under);
  if (!field || !dom::is_connected(field) || dom::is_disabled(field) || on_picker_button(field, input.x, input.y)) return;
  if (const dom::Node* modal = modal_dialog())
    if (!dom::contains(modal, field)) return;
  const bool date = field->is_tag("input") && dom::is_date_type(dom::input_type(field)), had = focused() == field;
  hand_focus_to(0);
  keys_used_ = false;
  set_focus(field);
  uint32_t at = 0;
  if (focused() != field || !text_place(field, input.x, input.y, &at)) return;   // (a listener of `focus` may have moved it on)
  date_typing_ = DateTyping();
  if (date) return dom::place_caret(field, at, at);
  if (input.shift && had) {
    caret_to(field, at, true);
    uint32_t start, end, caret;
    dom::get_selection(field, &start, &end, &caret);
    text_drag_.unit = 1;
    text_drag_.from = text_drag_.to = caret == start ? end : start;
  } else {
    text_drag_.unit = static_cast<uint8_t>((input.clicks + 2) % 3 + 1);
    text_unit(field, at, &text_drag_.from, &text_drag_.to);
    dom::place_caret(field, text_drag_.from, text_drag_.to);
  }
  text_drag_.node = field->serial;
}

void Page::drag_text(int32_t x, int32_t y) {
  dom::Node* field = doc_.by_serial(text_drag_.node);
  uint32_t at = 0, from = 0, to = 0;
  if (!field || focused() != field || !text_place(field, x, y, &at)) return;
  text_unit(field, at, &from, &to);
  if (from < text_drag_.from) dom::place_caret(field, text_drag_.to, from);
  else dom::place_caret(field, text_drag_.from, to > text_drag_.to ? to : text_drag_.to);
}

void Page::end_text_drag() {
  dom::Node* field = doc_.by_serial(text_drag_.node);
  text_drag_.node = 0;
  uint32_t start = 0, end = 0, caret;
  if (field) dom::get_selection(field, &start, &end, &caret);
  if (start != end) fire(field, "select", true);
}

void Page::caret_to(dom::Node* field, uint32_t to, bool extend) {
  uint32_t start, end, caret;
  dom::get_selection(field, &start, &end, &caret);
  dom::place_caret(field, !extend ? to : caret == start ? end : start, to);
}

bool Page::caret_line(dom::Node* field, paint::LineMove move, bool extend) {
  layout::BoxId box;
  uint32_t start, end, caret, at = 0;
  dom::get_selection(field, &start, &end, &caret);
  if (!laid_out_control(field, &box)) return false;
  const bool vertical = move == paint::LineMove::Up || move == paint::LineMove::Down;
  layout::LayoutUnit along = vertical && caret_goal_.node == field->serial && caret_goal_.caret == caret ? caret_goal_.along : layout::LayoutUnit::from_px(-1);
  layout::FontMeasurer measurer(*layout_fonts_, &style_cache_);
  if (!paint::caret_by_line(kept_.tree, box, field, measurer, move, &along, &at)) return false;
  caret_to(field, at, extend);
  caret_goal_ = {vertical ? field->serial : 0, at, along};
  return true;
}

// --- Dates, part by part

void Page::go_to_date_part(dom::Node* field, uint32_t part) {
  String shown(allocator_);
  dom::DatePart parts[dom::kMostDateParts];
  const uint32_t count = dom::date_shown(field, &shown) ? dom::date_parts(field, shown.view(), parts) : 0;
  date_typing_ = DateTyping();
  if (part < count) dom::place_caret(field, parts[part].start, parts[part].start);
}

void Page::fill_date_part(dom::Node* field, uint32_t part, int32_t number) {
  String had(allocator_), now(allocator_);
  dom::get_settled_value(field, &had);
  if (!dom::set_date_part(field, part, number)) return;
  field->form_state |= dom::kFormEdited;
  dom::get_settled_value(field, &now);
  if (!had.view().equals(now.view())) return input_changed(field, true);
  invalid_node_ = 0;
  invalid_text_.clear();
}

bool Page::date_key(dom::Node* field, FormKey k, char ch, uint8_t modifiers) {
  String shown(allocator_);
  dom::DatePart parts[dom::kMostDateParts];
  const uint32_t count = dom::date_shown(field, &shown) ? dom::date_parts(field, shown.view(), parts) : 0;
  if (count == 0) return false;
  const bool editable = !dom::is_read_only(field);
  if (k == FormKey::Character && (modifiers & 2) && !(modifiers & 4)) {   // the clipboard has the whole date
    String value(allocator_);
    dom::get_settled_value(field, &value);
    const char letter = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch;
    const auto set = [&](StringView text) {
      if (!dom::set_value(field, text)) return;
      field->form_state |= dom::kFormEdited;
      input_changed(field, true);
    };
    if (letter == 'c' || letter == 'x') {
      if (fire_clipboard(field, letter == 'x' ? "cut" : "copy") || value.empty()) return true;
      env_.clipboard_set(value.view());
      if (letter == 'x' && editable) set(StringView());
    } else if (letter == 'v') {
      String clip(allocator_);
      if (!fire_clipboard(field, "paste") && editable && env_.clipboard_get(&clip) && dom::valid_date_text(dom::input_type(field), clip.view().trimmed())) set(clip.view().trimmed());
    }
    return true;
  }
  if (modifiers & 6) return false;
  const uint32_t at = dom::date_part_at(parts, count, field->caret);
  const dom::DatePart& part = parts[at];
  switch (k) {
    case FormKey::Tab:
    case FormKey::Left:
    case FormKey::Right: {
      const bool back = k == FormKey::Left || (k == FormKey::Tab && (modifiers & 1));
      if (back ? at == 0 : at + 1 == count) return k != FormKey::Tab;   // (Tab goes on to the next control)
      go_to_date_part(field, back ? at - 1 : at + 1);
      return true;
    }
    case FormKey::Home: go_to_date_part(field, 0); return true;
    case FormKey::End: go_to_date_part(field, count - 1); return true;
    case FormKey::Backspace:
    case FormKey::Delete:
      date_typing_ = DateTyping();
      if (editable) fill_date_part(field, at, -1);
      return true;
    case FormKey::Up:
    case FormKey::Down: {
      date_typing_ = DateTyping();
      if (!editable) return true;
      const int32_t now = dom::date_part_number(shown.view(), part), by = k == FormKey::Up ? 1 : -1;
      int32_t next = by > 0 ? part.low : part.high / part.step * part.step;
      if (now >= 0) {
        const int32_t below = now - now % part.step;   // (one that is not a step goes to the next that is)
        next = below == now || part.step == 1 ? now + by * part.step : by > 0 ? below + part.step : below;
        if (part.year) next = next < part.low ? part.low : next > part.high ? part.high : next;
        else if (next > part.high) next = part.low;
        else if (next < part.low) next = part.high / part.step * part.step;
      } else if (part.year) {   // (from this year on)
        String today(allocator_);
        uint64_t year = 0;
        if (dom::date_text(dom::InputType::Date, static_cast<int64_t>(env_.now_ms() / 86400000.0), &today) && today.view().first(today.size() < 4 ? today.size() : 4).parse_uint(&year)) next = static_cast<int32_t>(year);
      }
      fill_date_part(field, at, next);
      return true;
    }
    case FormKey::Character: {
      if (ch == ' ') return false;   // (it opens the panel)
      const bool typing = date_typing_.node == field->serial && date_typing_.part == at && date_typing_.digits > 0;
      if (ch < '0' || ch > '9') {
        const bool sign = ch == '-' || ch == '/' || ch == '.' || ch == ':' || ch == ',' || ch == 'T' || ch == 't';
        if (sign && typing && at + 1 < count) go_to_date_part(field, at + 1);
        return true;
      }
      if (!editable) return true;
      const int32_t number = (typing ? date_typing_.number * 10 : 0) + (ch - '0');
      const uint32_t digits = (typing ? date_typing_.digits : 0) + 1, width = part.year ? 4 : part.high == 999 ? 3 : 2;
      fill_date_part(field, at, number < part.low ? -1 : number);
      if (focused() != field) return true;
      if (digits >= width || number * 10 > part.high) {
        go_to_date_part(field, at + 1 < count ? at + 1 : at);
      } else {
        date_typing_ = {field->serial, at, digits, number};
      }
      return true;
    }
    default: return false;
  }
}

bool Page::in_picker(int32_t x, int32_t y) const {
  if (colors_.open_for()) {
    const paint::IRect& panel = colors_.panel();
    if (colors_.in_window()) x -= scroll_.x, y -= scroll_.y;
    return x >= panel.x && x < panel.right() && y >= panel.y && y < panel.bottom();
  }
  if (!picker_.open_for()) return false;
  const paint::IRect& panel = picker_.panel();
  if (picker_.in_window()) x -= scroll_.x, y -= scroll_.y;
  return x >= panel.x && x < panel.right() && y >= panel.y && y < panel.bottom();
}

void Page::picker_did(const DatePicker::Outcome& outcome) {
  dom::Node* field = doc_.by_serial(picker_.open_for());
  if (outcome.close) picker_.close();
  String had(allocator_);
  if (field) dom::get_value(field, &had);
  if (field && outcome.changed && !had.view().equals(picker_.value()) && dom::set_value(field, picker_.value(), false)) {   // (the clock sets the time as it goes: Enter on it is no change)
    field->form_state |= dom::kFormEdited;
    input_changed(field, true);
  }
  doc_.touch();
  flush_errors();
}

bool Page::picker_key(FormKey k, char character, uint8_t modifiers) {
  static constexpr DatePicker::Key kKeys[] = {DatePicker::Key::Character, DatePicker::Key::Enter, DatePicker::Key::Character, DatePicker::Key::Character, DatePicker::Key::Tab,
                                              DatePicker::Key::Escape, DatePicker::Key::Left, DatePicker::Key::Right, DatePicker::Key::Up, DatePicker::Key::Down,
                                              DatePicker::Key::Home, DatePicker::Key::End, DatePicker::Key::PageUp, DatePicker::Key::PageDown, DatePicker::Key::Escape};
  static_assert(static_cast<int>(FormKey::F4) + 1 == sizeof(kKeys) / sizeof(kKeys[0]));
  DatePicker::Outcome outcome;
  const bool alt = modifiers & 4, colors = colors_.open_for() != 0;
  if (k == FormKey::F4 || (alt && (k == FormKey::Up || k == FormKey::Down))) outcome.close = true;   // (the keys that open it close it too, with what was chosen)
  else if (!alt && !(modifiers & 2)) {
    const DatePicker::Key key = kKeys[static_cast<uint32_t>(k)];
    const char typed = k == FormKey::Character ? character : '\0';
    outcome = colors ? colors_.key(key, typed, modifiers & 1) : picker_.key(key, typed, modifiers & 1);
  }
  if (colors) colors_did(outcome);
  else picker_did(outcome);
  return true;
}

bool Page::press_handle(dom::Node* under, int32_t x, int32_t y) {
  for (dom::Node* n = under; n; n = n->parent) {
    const BoxRect* box = n->is_element() && geometry_ready_ ? geometry_.find(n->serial) : nullptr;
    double inside_x, inside_y;
    if (!box || !box->clips || !place_in_box(n->serial, x, y, &inside_x, &inside_y)) continue;
    const double across = box->width, down = box->height, reach = paint::kResizeHandle + 1;   // (with a border of one pixel)
    if (inside_y < down - reach || inside_y > down || (inside_x < across - reach && inside_x > reach) || inside_x < 0 || inside_x > across) continue;
    Style style;
    if (!computed_style(n, &style) || style.resize == Resize::None || (inside_x < reach) != (style.direction == Direction::Rtl)) continue;
    resizing_ = {n->serial, x, y, across, down, style};
    return true;
  }
  return false;
}

void Page::drag_handle(int32_t x, int32_t y) {
  dom::Node* n = doc_.by_serial(resizing_.node);
  if (!n || !dom::is_connected(n)) return;
  double dx = x - resizing_.x, dy = y - resizing_.y;
  const BoxRect* box = geometry_ready_ ? geometry_.find(n->serial) : nullptr;
  if (paint::Affine back; box && box->place != 0 && places_[box->place].invert(&back)) {   // (the way the pointer went, as the box sees it)
    const double across = back.x_of(dx, dy) - back.x_of(0, 0);
    dy = back.y_of(dx, dy) - back.y_of(0, 0);
    dx = across;
  }
  if (resizing_.style.direction == Direction::Rtl) dx = -dx;
  resize_element(n, resizing_.style, resizing_.width + dx, resizing_.height + dy);
}

void Page::resize_element(dom::Node* n, const Style& style, double width, double height) {
  const BoxRect* box = geometry_ready_ ? geometry_.find(n->serial) : nullptr;
  if (!box) return;
  const auto set = [&](const char* name, double size, double around) {
    size = size < around + paint::kResizeHandle ? around + paint::kResizeHandle : size > 100000 ? 100000 : size;
    if (style.sizing == BoxSizing::ContentBox) size -= around;
    String text(allocator_);
    text.append_int(static_cast<int64_t>(size + 0.5));
    if (!text.append("px") || !write_inline_style(allocator_, n, name, text.view())) note_error("resize: out of memory");
  };
  const auto edges = [&](int first, int second) { return (style.border_px100[first] + style.border_px100[second] + style.padding[first].px100 + style.padding[second].px100) / 100.0; };
  if (style.resize != Resize::Vertical) set("width", width, edges(1, 3));
  if (style.resize != Resize::Horizontal) set("height", height, edges(0, 2));
  doc_.touch();
}

void Page::event_passes(const dom::Node* target, StringView type, bool bubbles) { objects_.heard(doc_, target, type, bubbles, static_cast<uint64_t>(env_.now_ms())); }

uint32_t Page::element_in_svg(uint32_t serial, double fx, double fy) {
  if (dom::frame_tag_of(serial)) {
    uint32_t inside = 0;
    const Frame* f = frame_of(serial, &inside);
    const uint32_t found = f && f->page ? f->page->element_in_svg(inside, fx, fy) : 0;
    return found == 0 ? 0 : dom::framed_serial(dom::frame_tag_of(serial), found);
  }
  List<uint32_t> found(allocator_);
  return objects_.elements_in_svg(doc_, serial, fx, fy, this, &found) && !found.empty() ? found[0] : 0;
}

bool Page::place_in_box(uint32_t node, double x, double y, double* inside_x, double* inside_y) const {
  const BoxRect* box = geometry_ready_ ? geometry_.find(node) : nullptr;
  if (!box) return false;
  if (box->window) x -= scroll_.x, y -= scroll_.y;
  if (paint::Affine back; box->place != 0 && places_[box->place].invert(&back)) {   // (in the box as it is before it is transformed)
    const double there = back.x_of(x, y);
    y = back.y_of(x, y);
    x = there;
  }
  *inside_x = x - box->x;
  *inside_y = y - box->y;
  return true;
}

bool Page::on_picker_button(const dom::Node* field, int32_t at_x, int32_t at_y) {
  if (!field->is_tag("input") || !dom::is_date_type(dom::input_type(field))) return false;
  double x, y;
  const BoxRect* box = geometry_ready_ ? geometry_.find(field->serial) : nullptr;
  if (!box || !place_in_box(field->serial, at_x, at_y, &x, &y)) return false;
  Style style;
  if (computed_style(field, &style) && style.direction == Direction::Rtl) return x >= 0 && x < DatePicker::kButton;
  return x < box->width && x >= box->width - DatePicker::kButton;
}

void Page::choose_option(dom::Node* option) {
  if (option->parent && option->parent->is_tag("datalist")) {   // a suggestion: the field takes it
    dom::Node* input = focused();
    if (input) {
      String v(allocator_);
      dom::option_value(option, &v);
      dom::set_value(input, v.view(), true);
      input->form_state |= dom::kFormEdited;
      input_changed(input, true);
    }
    return;
  }
  dom::Node* select = option->parent;
  while (select && !select->is_tag("select")) select = select->parent;
  if (!select || dom::is_disabled(option) || dom::is_disabled(select)) return;
  List<dom::Node*> options(allocator_);
  dom::select_options(select, &options);
  if (dom::has_attribute(select, "multiple")) {
    dom::set_checked(option, !dom::is_checked(option));
    select->form_state |= dom::kFormValueDirty;
  } else {
    for (uint64_t i = 0; i < options.count(); ++i)
      if (options[i] == option) dom::set_selected_index(select, static_cast<int32_t>(i));
    if (!dom::select_is_list(select)) open_select_ = 0;
  }
  set_focus(select);
  input_changed(select, true);
}

// A click (or Space / Enter) on a control or label or option. False if the node is none of those (the focus then leaves the form).
// The press of the pointer on a node moves the focus to the control under it (or out of the form, if it is on something else); labels and options leave it.
void Page::press_focus(dom::Node* node) {
  keys_used_ = false;
  for (dom::Node* p = node; p && p->is_element(); p = p->parent) {
    if (p->is_tag("option") || p->is_tag("label")) return;
    if (dom::is_focusable(p)) {   // (a link and what has a tabindex too)
      set_focus(p);
      return;
    }
    if (dom::is_listed_control(p) && !p->is_tag("fieldset") && !p->is_tag("output")) {
      set_focus(p);
      return;
    }
    if (p->is_tag("a")) break;
  }
  if (focus_) set_focus(nullptr);
}

bool Page::activate_control(dom::Node* node) {
  dom::Node* c = nullptr;
  for (dom::Node* p = node; p && p->is_element(); p = p->parent) {
    if ((dom::is_listed_control(p) && !p->is_tag("fieldset") && !p->is_tag("output")) || p->is_tag("option") || p->is_tag("label") ||
        (p->is_tag("summary") && p->parent && p->parent->is_tag("details"))) {
      c = p;
      break;
    }
    if (p->is_tag("a")) break;
  }
  dom::Node* done = bindings_ ? bindings_->take_pre_activated() : nullptr;
  if (!c) {
    const dom::Node* kept = focused();   // (it stays on what was pressed)
    if (kept && !press_prevented_ && !dom::contains(kept, node)) set_focus(nullptr);
    return false;
  }
  if (done == c) return true;   // (a checkbox or radio button that its click event already changed)
  if (c->is_tag("summary")) {
    toggle_details(c->parent);
    return true;
  }
  if (c->is_tag("label")) {
    dom::Node* target = nullptr;
    StringView f;
    auto labelable = [](const dom::Node* d) {
      return d->is_tag("button") || d->is_tag("select") || d->is_tag("textarea") || (d->is_tag("input") && dom::input_type(d) != dom::InputType::Hidden);
    };
    if (dom::get_attribute(c, "for", &f)) {
      dom::Node* e = doc_.element_by_id(f);
      if (e && labelable(e)) target = e;
    } else {
      for (dom::Node* d = c->first_child; d && !target; d = dom::next_in_tree(d, c))
        if (d->is_element() && labelable(d)) target = d;
    }
    if (target && target != node && !dom::is_disabled(target)) {
      set_focus(target);
      if (fire(target, "click", true, true)) activate_control(target);
    }
    return true;
  }
  if (dom::is_disabled(c)) return true;
  if (c->is_tag("option")) {
    choose_option(c);
    return true;
  }
  if (c->is_tag("select")) {
    if (!dom::select_is_list(c)) toggle_list(c);
    return true;
  }
  if (c->is_tag("input")) {
    const dom::InputType t = dom::input_type(c);
    if (dom::is_date_type(t)) {
      if (clicking_ && on_picker_button(c, click_x_, click_y_)) {
        (void)toggle_picker(c);
      } else if (picker_.open_for() == c->serial) {   // (a click beside the panel)
        picker_.close();
        doc_.touch();
      }
      return true;
    }
    if (t == dom::InputType::File) {
      env_.pick_file(c->serial, dom::has_attribute(c, "multiple"));
      return true;
    }
    if (t == dom::InputType::Color) {
      (void)toggle_colors(c);
      return true;
    }
    if (t == dom::InputType::Checkbox) {
      c->form_state &= static_cast<uint16_t>(~dom::kFormIndeterminate);
      dom::set_checked(c, !dom::is_checked(c));
      input_changed(c, true);
      return true;
    }
    if (t == dom::InputType::Radio) {
      if (!dom::is_checked(c)) {
        dom::set_checked(c, true);
        input_changed(c, true);
      }
      return true;
    }
  }
  if (dom::is_submit_button(c)) submit_form(dom::form_owner(c), c, true);
  else if (dom::is_reset_button(c)) reset_form(dom::form_owner(c));
  return true;
}

void Page::reset_form(dom::Node* form) {
  if (!form) return;
  if (!fire(form, "reset", true, true)) {
    flush_errors();
    return;
  }
  dom::reset_form(form);
  invalid_node_ = 0;
  invalid_text_.clear();
  if (dom::Node* f = focused()) dom::get_value(f, &focus_value_);
  doc_.touch();
  flush_errors();
}

bool Page::report_validity(dom::Node* control) {
  dom::ValidityHooks hooks;
  hooks.has_custom_error = &Page::custom_error;
  hooks.context = this;
  const uint32_t flags = dom::validity(control, &hooks);
  if (flags == 0) return true;
  if (fire(control, "invalid", false, true)) {
    String message(allocator_);
    if (!(flags & dom::kCustomError) || !bindings_ || !bindings_->custom_validity(control, &message)) dom::validation_message(control, flags, &message);
    invalid_node_ = control->serial;
    invalid_text_.assign(message.view());
    set_focus(control);
  }
  doc_.touch();
  flush_errors();
  return false;
}

void Page::submit_form(dom::Node* form, dom::Node* submitter, bool interactive) {
  if (!form) return;
  if (interactive) {
    const bool unchecked = dom::has_attribute(form, "novalidate") || (submitter && dom::has_attribute(submitter, "formnovalidate"));
    if (!unchecked) {
      dom::ValidityHooks hooks;
      hooks.has_custom_error = &Page::custom_error;
      hooks.context = this;
      List<dom::Node*> controls(allocator_);
      dom::form_controls(form, &controls);
      bool any = false;
      for (uint64_t i = 0; i < controls.count(); ++i) {
        const uint32_t flags = dom::validity(controls[i], &hooks);
        if (flags == 0) continue;
        if (!any) {
          any = true;
          report_validity(controls[i]);
        } else {
          fire(controls[i], "invalid", false, true);
        }
      }
      if (any) return;
    }
    invalid_node_ = 0;
    invalid_text_.clear();
    const bool go = fire(form, "submit", true, true, submitter);
    flush_errors();
    if (!go) return;
  }
  send_form(form, submitter);
}

void Page::send_form(dom::Node* form, dom::Node* submitter) {
  auto pick = [&](const char* own, const char* fallback, StringView* out) {
    StringView v;
    if (submitter && dom::get_attribute(submitter, own, &v) && !v.empty()) {
      *out = v;
      return true;
    }
    if (dom::get_attribute(form, fallback, &v)) {
      *out = v;
      return true;
    }
    return false;
  };
  StringView method, action, enctype;
  pick("formmethod", "method", &method);
  const bool has_action = pick("formaction", "action", &action) && !action.trimmed().empty();
  pick("formenctype", "enctype", &enctype);
  if (method.trimmed().equals_ignore_case("dialog")) {   // the dialog the form is in closes, with the value of the button that was pressed
    dom::Node* dialog = form->parent;
    while (dialog && !dialog->is_tag("dialog")) dialog = dialog->parent;
    String value(allocator_);
    if (submitter) dom::get_value(submitter, &value);
    if (dialog) close_dialog_text(dialog, value.view());
    return;
  }
  const bool post = method.trimmed().equals_ignore_case("post");
  // The encoding of the bodies: the first usable one of accept-charset, else that of the page.
  dom::Encoding encoding = static_cast<dom::Encoding>(doc_.character_encoding);
  StringView accept;
  if (dom::get_attribute(form, "accept-charset", &accept)) {
    StringView rest = accept, token;
    while (rest.next_token(' ', &token)) {
      dom::Encoding found;
      if (!token.empty() && dom::find_encoding(token, &found)) {
        encoding = found;
        break;
      }
    }
  }
  encoding = dom::output_encoding(encoding);
  StringView named;   // the frame (or window) the answer goes to
  if (!pick("formtarget", "target", &named) || named.trimmed().empty()) named = dom::browsing_target(form);
  named = named.trimmed();
  List<dom::Entry> entries(allocator_);
  if (!dom::form_entries(form, submitter, &entries)) return;
  String target(allocator_);
  if (has_action) {
    if (action.trimmed().starts_with("javascript:") || action.trimmed().starts_with("mailto:")) return;
    if (!resolve(action.trimmed(), &target)) return;
  } else {
    target.assign(address_.view());
  }
  const uint64_t hash = target.view().find('#');
  if (hash != StringView::npos) target.truncate(hash);
  String body(allocator_);
  if (!post) {
    const uint64_t query = target.view().find('?');
    if (query != StringView::npos) target.truncate(query);
    if (!dom::encode_urlencoded(entries, encoding, &body)) return;
    target.push_back('?');
    target.append(body.view());
    if (!send_to_target(named, target.view(), nullptr, StringView(), dom::opens_without_opener(form))) env_.navigate(target.view(), false);
    return;
  }
  StringView type = "application/x-www-form-urlencoded";
  String content_type(allocator_);
  const StringView kind = enctype.trimmed();
  bool ok;
  if (kind.equals_ignore_case("multipart/form-data")) {
    static const char kBoundary[] = "----TheoryCraftOSFormBoundary7MA4YWxkTrZu0gW";
    ok = dom::encode_multipart(entries, kBoundary, &body);
    content_type.assign("multipart/form-data; boundary=");
    content_type.append(kBoundary);
    type = content_type.view();
  } else if (kind.equals_ignore_case("text/plain")) {
    ok = dom::encode_plain(entries, &body);
    type = "text/plain";
  } else {
    ok = dom::encode_urlencoded(entries, encoding, &body);
  }
  if (!ok) return;
  String posted_type(allocator_);
  posted_type.assign(type);
  if (!send_to_target(named, target.view(), posted_type.c_str(), body.view(), dom::opens_without_opener(form))) env_.navigate_post(target.view(), type, body.view());
}

// Tab and Shift+Tab: the next control (or the one before), and out of the form after the last one.
// Can the user see the element, as far as its styles say? (What is not there cannot be stepped to.)
bool Page::shows(const dom::Node* n) {
  Style s;
  if (!computed_style(n, &s) || s.visibility != Visibility::Visible) return false;
  for (const dom::Node* p = n; p && p->is_element(); p = p->parent)
    if (!computed_style(p, &s) || s.display == Display::None) return false;
  return true;
}

bool Page::move_focus(int32_t direction, uint32_t from) {
  if (from == 0) from = focus_;
  // (a frame is one of the stops if there is something to stop at in it: the focus goes on in its page)
  const auto frame_with_controls = [&](const dom::Node* n) -> Page* {
    Frame* f = n->is_tag("iframe") ? frame_at(n->serial) : nullptr;
    return f && f->page && f->shown && f->page->has_controls() ? f->page.get() : nullptr;
  };
  List<dom::Node*> order(allocator_);
  dom::Node* modal = modal_dialog();
  for (dom::Node* n = doc_.root(); n; n = dom::next_in_tree(n, doc_.root()))
    if (n->is_element() && (dom::is_focusable(n) || frame_with_controls(n)) && dom::tab_order(n) >= 0 && (!modal || dom::contains(modal, n)) && shows(n)) order.push_back(n);
  // (the positive tabindex values come first; among equals it is the order of the document)
  const auto key_of = [](const dom::Node* n) { return dom::tab_order(n) > 0 ? dom::tab_order(n) : INT32_MAX; };
  for (uint64_t i = 1; i < order.count(); ++i)
    for (uint64_t k = i; k > 0 && key_of(order[k - 1]) > key_of(order[k]); --k) {
      dom::Node* later = order[k - 1];
      order[k - 1] = order[k];
      order[k] = later;
    }
  if (order.count() == 0) return false;
  int64_t at = -1;
  for (uint64_t i = 0; i < order.count(); ++i)
    if (order[i]->serial == from) at = static_cast<int64_t>(i);
  int64_t next = at < 0 ? (direction > 0 ? 0 : static_cast<int64_t>(order.count()) - 1) : at + direction;
  for (; next >= 0 && next < static_cast<int64_t>(order.count()); next += direction) {
    dom::Node* n = order[static_cast<uint64_t>(next)];
    if (Page* page = frame_with_controls(n)) {
      set_focus(nullptr);
      page->keys_used_ = true;
      if (!page->move_focus(direction)) continue;   // (there is nothing in it that shows)
      active_frame_ = reveal_node_ = n->serial;
      return true;
    }
    active_frame_ = 0;
    set_focus(n);
    if (focus_ == n->serial && n->is_tag("input")) {
      const dom::InputType t = dom::input_type(n);
      String text(allocator_);
      dom::get_value(n, &text);
      if (dom::is_date_type(t)) dom::place_caret(n, 0, direction > 0 ? 0 : 0xFFFE);   // (its first or last part)
      else if (dom::is_text_field(t)) dom::set_selection(n, 0, static_cast<uint32_t>(text.size()));   // (typing replaces what is there)
    }
    reveal_node_ = focus_;
    return true;
  }
  set_focus(nullptr);
  return false;
}

bool Page::key(FormKey k, char character, uint8_t modifiers) {
  for (uint64_t i = 0; i < frames_.count(); ++i) {
    if (!frames_[i]->page || !frames_[i]->page->has_focus()) continue;
    const uint32_t frame = frames_[i]->serial;
    if (frames_[i]->page->key(k, character, modifiers)) return true;
    if (k != FormKey::Tab) return false;
    keys_used_ = true;
    return move_focus((modifiers & 1) ? -1 : 1, frame);   // (past the last control of the frame: on in this page)
  }
  keys_used_ = true;
  dom::Node* n = focused();
  dom::Node* target = n;
  if (!n) {
    Frame* active = frame_at(active_frame_);
    if (active && active->page && active->page->hears_keys()) {   // (the page that was clicked last)
      if (active->page->key(k, character, modifiers)) return true;
      if (k != FormKey::Tab) return false;
    } else if (bindings_ && bindings_->hears_keys()) {
      target = doc_.body() ? doc_.body() : doc_.document_element();
    } else {
      for (uint64_t i = 0; i < frames_.count(); ++i) {
        if (!frames_[i]->page || !frames_[i]->page->hears_keys()) continue;
        if (frames_[i]->page->key(k, character, modifiers)) return true;
        if (k != FormKey::Tab) return false;
        break;
      }
    }
  }
  if (n && (picker_.open_for() == n->serial || colors_.open_for() == n->serial)) return picker_key(k, character, modifiers);
  if (bindings_ && target) {
    static const struct {
      FormKey key;
      const char* name;
      double code;
    } kNames[] = {{FormKey::Enter, "Enter", 13}, {FormKey::Backspace, "Backspace", 8}, {FormKey::Delete, "Delete", 46}, {FormKey::Tab, "Tab", 9},
                  {FormKey::Escape, "Escape", 27}, {FormKey::Left, "ArrowLeft", 37}, {FormKey::Up, "ArrowUp", 38}, {FormKey::Right, "ArrowRight", 39},
                  {FormKey::Down, "ArrowDown", 40}, {FormKey::Home, "Home", 36}, {FormKey::End, "End", 35},
                  {FormKey::PageUp, "PageUp", 33}, {FormKey::PageDown, "PageDown", 34}, {FormKey::F4, "F4", 115}};
    EventInit init;
    init.shift = modifiers & 1;
    init.ctrl = modifiers & 2;
    init.alt = modifiers & 4;
    init.key[0] = 0;
    if (k == FormKey::Character) {
      init.key[0] = character;
      init.key[1] = 0;
      init.key_code = character >= 'a' && character <= 'z' ? character - 32 : character;
    } else {
      for (const auto& e : kNames)
        if (e.key == k) {
          const char* p = e.name;
          for (uint32_t i = 0; i < 15 && *p; ++i) init.key[i] = *p++;
          init.key_code = e.code;
        }
    }
    const bool go = bindings_->dispatch(target, "keydown", init);
    flush_errors();
    if (!go) return true;
    if (k == FormKey::Character || k == FormKey::Enter) {
      const bool press = bindings_->dispatch(target, "keypress", init);
      flush_errors();
      if (!press) return true;
    }
    n = focused();      // (a listener may have moved it)
    const bool consumed = n ? press_key(n, k, character, modifiers) : key_without_focus(k, character, modifiers);
    bindings_->dispatch(focused() ? focused() : target, "keyup", init);
    flush_errors();
    return consumed;
  }
  return n ? press_key(n, k, character, modifiers) : key_without_focus(k, character, modifiers);
}

// What a key does when nothing has the focus.
bool Page::key_without_focus(FormKey k, char character, uint8_t modifiers) {
  if (k == FormKey::Character && (modifiers & 2) && !(modifiers & 4) && (character == 'a' || character == 'c' || character == 'x' || character == 'v' || character == 'A' || character == 'C' || character == 'X' || character == 'V')) {
    page_clipboard_key(nullptr, character);
    return true;
  }
  if (k == FormKey::Escape) {
    if (dom::Node* modal = modal_dialog()) {
      if (fire(modal, "cancel", false, true)) close_dialog_text(modal, StringView());
      return true;
    }
    return false;
  }
  if (k != FormKey::Tab) return false;
  return move_focus((modifiers & 1) ? -1 : 1);
}

bool Page::press_key(dom::Node* n, FormKey k, char ch, uint8_t modifiers) {
  const bool shift = modifiers & 1, ctrl = modifiers & 2, alt = modifiers & 4;
  if (k == FormKey::Character && ctrl && !alt && (ch == 'a' || ch == 'c' || ch == 'x' || ch == 'v' || ch == 'A' || ch == 'C' || ch == 'X' || ch == 'V')) {
    const bool text_field = (n->is_tag("input") && dom::is_text_field(dom::input_type(n))) || n->is_tag("textarea");
    if (!text_field) {   // (a button or link has focus: the keys work on the page)
      page_clipboard_key(n, ch);
      return true;
    }
  }
  const bool date = n->is_tag("input") && dom::is_date_type(dom::input_type(n));
  if (k == FormKey::Tab) {
    if (date && date_key(n, k, ch, modifiers)) return true;
    return move_focus(shift ? -1 : 1);
  }
  if (k == FormKey::Escape) {
    dom::Node* modal = open_select_ ? nullptr : modal_dialog();
    if (open_select_) {
      open_select_ = 0;
      doc_.touch();
    } else if (modal) {
      if (fire(modal, "cancel", false, true)) close_dialog_text(modal, StringView());
    } else {
      set_focus(nullptr);
    }
    return true;
  }
  const bool space = k == FormKey::Character && ch == ' ';
  if (n->is_tag("input") || n->is_tag("textarea")) {
    const dom::InputType t = n->is_tag("input") ? dom::input_type(n) : dom::InputType::Text;
    if (dom::is_text_field(t)) {
      const bool editable = !dom::is_read_only(n);
      const bool textarea = n->is_tag("textarea");
      auto filtered = [&](char c) { return t != dom::InputType::Number || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == 'e' || c == 'E'; };
      if (date && date_key(n, k, ch, modifiers)) return true;
      if (k == FormKey::Character && ctrl && !alt) {   // the clipboard, and select all
        uint32_t s, e, caret;
        dom::get_selection(n, &s, &e, &caret);
        String v(allocator_);
        dom::get_value(n, &v);
        if (ch == 'a' || ch == 'A') {
          dom::set_selection(n, 0, static_cast<uint32_t>(v.size()));
        } else if (ch == 'c' || ch == 'C' || ch == 'x' || ch == 'X') {
          const bool cut = ch == 'x' || ch == 'X';
          const bool handled = fire_clipboard(n, cut ? "cut" : "copy");   // (a script may do it all itself)
          if (!handled && s < e && (!cut || editable)) {
            if (t != dom::InputType::Password) env_.clipboard_set(v.view().substr(s, e - s));
            if (cut && t != dom::InputType::Password && dom::delete_selection(n, 1)) input_changed(n, false);
          }
        } else if (ch == 'v' || ch == 'V') {
          const bool handled = fire_clipboard(n, "paste");
          String clip(allocator_);
          if (!handled && editable && env_.clipboard_get(&clip)) paste_text(n, clip.view());
        }
        doc_.touch();
        return true;
      }
      if (date && (space || k == FormKey::F4 || (alt && (k == FormKey::Down || k == FormKey::Up))) && toggle_picker(n)) return true;
      if (date && k != FormKey::Enter) return false;
      if (textarea && alt && shift && (k == FormKey::Left || k == FormKey::Right || k == FormKey::Up || k == FormKey::Down)) {   // what the handle in the corner does
        Style style;
        const BoxRect* box = geometry_ready_ ? geometry_.find(n->serial) : nullptr;
        if (!box || !computed_style(n, &style) || style.resize == Resize::None) return true;
        constexpr double kStep = 16;
        resize_element(n, style, box->width + (k == FormKey::Right ? kStep : k == FormKey::Left ? -kStep : 0), box->height + (k == FormKey::Down ? kStep : k == FormKey::Up ? -kStep : 0));
        return true;
      }
      if (k == FormKey::Character && !alt) {
        if (!editable || static_cast<uint8_t>(ch) < 32 || static_cast<uint8_t>(ch) > 126 || !filtered(ch)) return true;
        if (dom::replace_selection(n, StringView(&ch, 1), true)) input_changed(n, false);
        return true;
      }
      if (ctrl && !alt && (k == FormKey::Left || k == FormKey::Right || k == FormKey::Backspace || k == FormKey::Delete)) {   // by words
        String v(allocator_);
        dom::get_value(n, &v);
        uint32_t s, e, caret;
        dom::get_selection(n, &s, &e, &caret);
        Style style;
        const bool erase = k == FormKey::Backspace || k == FormKey::Delete, rtl = !erase && computed_style(n, &style) && style.direction == Direction::Rtl;
        const int way = (k == FormKey::Left || k == FormKey::Backspace) != rtl ? -1 : 1;
        const uint32_t to = t == dom::InputType::Password ? (way < 0 ? 0 : static_cast<uint32_t>(v.size())) : dom::word_step(v.view(), caret, way);
        if (!erase) {
          caret_to(n, to, shift);
          return true;
        }
        if (!editable) return true;
        if (s == e) dom::place_caret(n, caret, to);
        dom::get_selection(n, &s, &e, &caret);
        if (s != e && dom::delete_selection(n, way)) input_changed(n, false);
        return true;
      }
      if (k == FormKey::Backspace || k == FormKey::Delete) {
        if (editable && dom::delete_selection(n, k == FormKey::Backspace ? -1 : 1)) input_changed(n, false);
        return true;
      }
      if (k == FormKey::Left || k == FormKey::Right) {
        Style style;   // (in text from right to left, what is further on is to the left)
        const bool rtl = computed_style(n, &style) && style.direction == Direction::Rtl;
        dom::move_caret(n, (k == FormKey::Left) != rtl ? -1 : 1, shift);
        return true;
      }
      if (k == FormKey::Home || k == FormKey::End) {
        if (textarea && !ctrl && caret_line(n, k == FormKey::Home ? paint::LineMove::Start : paint::LineMove::End, shift)) return true;
        dom::move_caret(n, k == FormKey::Home ? INT32_MIN : INT32_MAX, shift);
        return true;
      }
      if (k == FormKey::Enter) {
        if (textarea) {
          if (editable && dom::replace_selection(n, "\n", true)) input_changed(n, false);
          return true;
        }
        String now(allocator_);
        dom::get_value(n, &now);
        if (!now.view().equals(focus_value_.view())) {
          fire(n, "change", true);
          focus_value_.assign(now.view());
        }
        dom::Node* form = dom::form_owner(n);
        if (!form) return true;
        List<dom::Node*> controls(allocator_);
        dom::form_controls(form, &controls);
        dom::Node* button = nullptr;
        uint32_t fields = 0;
        for (uint64_t i = 0; i < controls.count(); ++i) {
          if (!button && dom::is_submit_button(controls[i]) && !dom::is_disabled(controls[i])) button = controls[i];
          if (controls[i]->is_tag("input") && dom::is_text_field(dom::input_type(controls[i]))) ++fields;
        }
        if (button) {
          if (fire(button, "click", true, true)) activate_control(button);
        } else if (fields <= 1) {
          submit_form(form, nullptr, true);
        }
        return true;
      }
      if (k == FormKey::Up || k == FormKey::Down) {
        if (textarea) {   // (a line up or down, at the same place in it)
          if (caret_line(n, k == FormKey::Up ? paint::LineMove::Up : paint::LineMove::Down, shift)) return true;
          String v(allocator_);
          dom::get_value(n, &v);
          uint32_t s, e, caret;
          dom::get_selection(n, &s, &e, &caret);
          uint64_t line_start = caret;
          while (line_start > 0 && v[line_start - 1] != '\n') --line_start;
          const uint64_t column = caret - line_start;
          int64_t target = caret;
          if (k == FormKey::Up) {
            if (line_start == 0) target = 0;
            else {
              uint64_t prev_start = line_start - 1;
              while (prev_start > 0 && v[prev_start - 1] != '\n') --prev_start;
              const uint64_t prev_len = line_start - 1 - prev_start;
              target = static_cast<int64_t>(prev_start + (column < prev_len ? column : prev_len));
            }
          } else {
            uint64_t line_end = caret;
            while (line_end < v.size() && v[line_end] != '\n') ++line_end;
            if (line_end >= v.size()) target = static_cast<int64_t>(v.size());
            else {
              uint64_t next_end = line_end + 1;
              while (next_end < v.size() && v[next_end] != '\n') ++next_end;
              const uint64_t next_len = next_end - (line_end + 1);
              target = static_cast<int64_t>(line_end + 1 + (column < next_len ? column : next_len));
            }
          }
          caret_to(n, static_cast<uint32_t>(target), shift);
          return true;
        }
        if (t == dom::InputType::Number) {
          if (editable && dom::step_value(n, k == FormKey::Up ? 1 : -1)) input_changed(n, true);
          return true;
        }
        return false;
      }
      return false;
    }
    if (t == dom::InputType::Color) {
      return (space || k == FormKey::Enter || k == FormKey::F4 || (alt && (k == FormKey::Up || k == FormKey::Down))) && toggle_colors(n);
    }
    if (t == dom::InputType::File) {
      if (space || k == FormKey::Enter) {
        env_.pick_file(n->serial, dom::has_attribute(n, "multiple"));
        return true;
      }
      return false;
    }
    if (t == dom::InputType::Range) {
      int32_t steps = 0;
      if (k == FormKey::Left || k == FormKey::Down) steps = -1;
      else if (k == FormKey::Right || k == FormKey::Up) steps = 1;
      else if (k == FormKey::Home) steps = -100000;
      else if (k == FormKey::End) steps = 100000;
      if (steps == 0) return false;
      if (dom::step_value(n, steps)) input_changed(n, true);
      return true;
    }
    if (t == dom::InputType::Checkbox || t == dom::InputType::Radio) {
      if (space) {
        if (fire(n, "click", true, true)) activate_control(n);
        return true;
      }
      if (t == dom::InputType::Radio && (k == FormKey::Left || k == FormKey::Right || k == FormKey::Up || k == FormKey::Down)) {
        const int32_t dir = (k == FormKey::Left || k == FormKey::Up) ? -1 : 1;
        List<dom::Node*> group(allocator_);
        dom::Node* owner = dom::form_owner(n);
        const dom::Node* root = owner ? owner : doc_.root();
        StringView name;
        dom::get_attribute(n, "name", &name);
        for (dom::Node* d = root->first_child; d; d = dom::next_in_tree(d, root))
          if (d->is_tag("input") && dom::input_type(d) == dom::InputType::Radio && dom::form_owner(d) == owner && !dom::is_disabled(d)) {
            StringView other;
            dom::get_attribute(d, "name", &other);
            if (other.equals(name)) group.push_back(d);
          }
        for (uint64_t i = 0; i < group.count(); ++i)
          if (group[i] == n) {
            dom::Node* next = group[(i + group.count() + (dir > 0 ? 1 : group.count() - 1)) % group.count()];
            set_focus(next);
            if (!dom::is_checked(next)) {
              dom::set_checked(next, true);
              input_changed(next, true);
            }
            break;
          }
        return true;
      }
      return k == FormKey::Enter ? (submit_form(dom::form_owner(n), nullptr, true), true) : false;
    }
    if (dom::is_button(n)) {
      if (space || k == FormKey::Enter) {
        if (fire(n, "click", true, true)) activate_control(n);
        return true;
      }
      return false;
    }
    return false;
  }
  if (n->is_tag("button")) {
    if (space || k == FormKey::Enter) {
      if (fire(n, "click", true, true)) activate_control(n);
      return true;
    }
    return false;
  }
  if (n->is_tag("summary")) {
    if (space || k == FormKey::Enter) {
      if (fire(n, "click", true, true)) activate_control(n);
      return true;
    }
    return false;
  }
  if (n->is_tag("a") || n->is_tag("area")) {   // (Enter follows a link)
    if (k != FormKey::Enter) return false;
    StringView href;
    if (!dom::get_attribute(n, "href", &href)) return false;
    if (!bindings_) {
      click(n->serial, 0, 0);
      return true;
    }
    EventInit init;
    if (bindings_->dispatch(n, "click", init)) bindings_->activate(n);
    flush_errors();
    return true;
  }
  if (n->is_tag("select")) {
    if (k == FormKey::Enter || space || k == FormKey::F4 || (alt && (k == FormKey::Up || k == FormKey::Down))) {
      if (!dom::select_is_list(n)) toggle_list(n);
      return true;
    }
    if (k == FormKey::Up || k == FormKey::Down || k == FormKey::Left || k == FormKey::Right) {
      List<dom::Node*> options(allocator_);
      dom::select_options(n, &options);
      const int32_t dir = (k == FormKey::Up || k == FormKey::Left) ? -1 : 1;
      int32_t at = dom::selected_index(n);
      for (int32_t i = at + dir; i >= 0 && i < static_cast<int32_t>(options.count()); i += dir) {
        if (dom::is_disabled(options[static_cast<uint64_t>(i)])) continue;
        dom::set_selected_index(n, i);
        input_changed(n, true);
        break;
      }
      return true;
    }
    if (k == FormKey::Home || k == FormKey::End) return true;
  }
  return false;
}


// --- Frames ------------------------------------------------------------------------------------------------------------------------

bool Page::lazy_due() {
  if (objects_.images_due()) return true;
  for (const UniquePointer<Frame>& f : frames_)
    if ((f->waiting && f->due) || (f->page && f->shown && f->page->lazy_due())) return true;
  return false;
}

bool Page::changed() {
  if (doc_.version() != rendered_version_ || media_ != rendered_media_ || fragment_pending_ || scroll_node_ || reveal_node_ || scroll_dirty_ || frame_scrolled_ || fonts_dirty_ || caret_dirty_ || canvas_wanted_.count() != 0 || objects_.images_due()) return true;
  for (const UniquePointer<Frame>& f : frames_) {
    Page* p = f->page.get();
    if (f->waiting && f->due) return true;
    if (p && (f->shown ? p->changed() || p->scroll_asked_ : p->doc_.version() != p->settled_version_)) return true;
  }
  return false;
}

bool Page::has_focus() const {
  if (focus_ != 0) return true;
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page && frames_[i]->page->has_focus()) return true;
  return false;
}

bool Page::hears_keys() {
  if (bindings_ && bindings_->hears_keys()) return true;
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page && frames_[i]->page->hears_keys()) return true;
  return false;
}

WheelInterest Page::wheel_interest() {
  WheelInterest most = bindings_ ? bindings_->wheel_interest() : WheelInterest::None;
  for (uint64_t i = 0; i < frames_.count(); ++i) {
    const WheelInterest one = frames_[i]->page ? frames_[i]->page->wheel_interest() : WheelInterest::None;
    most = one > most ? one : most;
  }
  return most;
}

bool Page::caret_blinks() const {
  if (focus_ != 0) {
    const dom::Node* n = doc_.by_serial(focus_);
    if (n && ((n->is_tag("input") && dom::is_text_field(dom::input_type(n))) || n->is_tag("textarea"))) return true;
  }
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page && frames_[i]->page->caret_blinks()) return true;
  return false;
}

void Page::set_caret_visible(bool visible) {
  if (visible != caret_visible_) {
    caret_visible_ = visible;
    if (caret_blinks()) caret_dirty_ = true;
  }
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page) frames_[i]->page->set_caret_visible(visible);
}

bool Page::take_visual_change() {
  bool dirty = objects_.take_dirty();
  for (const UniquePointer<Frame>& f : frames_) dirty = (f->page && f->page->take_visual_change()) || dirty;
  return dirty;
}

uint32_t Page::take_visual_changes(ArrayView<uint32_t> nodes) {
  uint32_t count = objects_.take_changes(nodes);
  bool everything = count == PageObjects::kChangedEverything;
  for (const UniquePointer<Frame>& f : frames_) {
    if (!f->page) continue;
    uint32_t inside[16];
    const uint32_t more = f->page->take_visual_changes(ArrayView<uint32_t>(inside, 16));
    if (more == 0 || !f->shown) continue;
    if (everything || more == PageObjects::kChangedEverything || more > nodes.size() - count) {
      everything = true;
      continue;
    }
    for (const uint32_t node : ArrayView<const uint32_t>(inside, more)) nodes[count++] = frame_node(f->serial, node);
  }
  return everything ? PageObjects::kChangedEverything : count;
}

const HtmlDocument* Page::frame_document(const dom::Node* iframe, uint32_t* tag) {
  Frame* f = frame_at(iframe->serial);
  if (!f || !f->page) return nullptr;
  f->shown = true;
  if (f->drawn != Frame::Drawn::Text || f->page->changed()) {
    f->page->render(&f->doc);
    f->drawn = Frame::Drawn::Text;
  }
  *tag = frame_tag(f->serial, 0);
  if (*tag != kNoFrameTag && !painter_.set(*tag, &f->page->painter_, 0)) [[unlikely]] *tag = kNoFrameTag;
  f->tags.clear();
  if (!f->tags.push_back(static_cast<uint16_t>(*tag))) [[unlikely]] return nullptr;
  return &f->doc;
}

// A file input of a frame was clicked: the browser is asked with the serial the element has in this page, so that the file comes back to it.
void Page::frame_pick_file(uint32_t frame_serial, uint32_t node_serial, bool multiple) {
  if (frame_at(frame_serial)) env_.pick_file(dom::framed_serial(frame_tag(frame_serial, dom::frame_tag_of(node_serial)), node_serial), multiple);
}

void Page::file_chosen(uint32_t node_serial, StringView name, StringView type, ConstByteView bytes) {
  if (dom::frame_tag_of(node_serial)) {
    uint32_t inside = 0;
    if (Frame* f = frame_of(node_serial, &inside)) f->page->file_chosen(inside, name, type, bytes);
    return;
  }
  dom::Node* n = doc_.by_serial(node_serial);
  if (!n || !n->is_tag("input") || dom::input_type(n) != dom::InputType::File) return;
  dom::add_file(n, name, type, bytes, !dom::has_attribute(n, "multiple"));
  input_changed(n, true);
  flush_errors();
}

Page::Frame* Page::frame_at(uint32_t iframe) {
  if (iframe == 0) return nullptr;
  const uint64_t count = frames_.count(), start = frame_hint_ < count ? frame_hint_ : 0;
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t at = start + i < count ? start + i : start + i - count;
    if (frames_[at]->serial != iframe) continue;
    frame_hint_ = at;
    return frames_[at].get();
  }
  return nullptr;
}

uint32_t Page::frame_count() const {
  uint32_t count = 0;
  for (const UniquePointer<Frame>& f : frames_) count += 1 + (f->page ? f->page->frame_count() : 0);
  return count;
}

bool Page::holds_address(StringView address) const {
  const auto without_fragment = [](StringView a) {
    const uint64_t at = a.find('#');
    return at == StringView::npos ? a : a.first(at);
  };
  for (const Page* p = this; p; p = p->parent_)
    if (without_fragment(p->address_.view()).equals(without_fragment(address))) return true;
  return false;
}

// The page in a frame goes: no picture of it is drawn any more.
void Page::drop_frame_page(Frame& frame) {
  if (frame.page) painter_.forget(&frame.page->painter_);
  frame.page.reset();
  frame.picture.reset();
  frame.drawn = Frame::Drawn::Nothing;
  frame.placed = false;
}

uint32_t Page::frame_tag(uint32_t iframe, uint32_t inner) {
  if (inner >= kNoFrameTag) return kNoFrameTag;
  const uint32_t count = static_cast<uint32_t>(frame_tags_.count());
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t at = tag_hint_ + i < count ? tag_hint_ + i : tag_hint_ + i - count;
    if (frame_tags_[at].iframe != iframe || frame_tags_[at].inner != inner) continue;
    tag_hint_ = at;
    return at + 1;
  }
  if (count < kMaxFrameTags) return frame_tags_.push_back({iframe, inner}) ? count + 1 : kNoFrameTag;
  for (uint32_t i = 0; i < count; ++i) {   // (all are given out: the one of a frame that is gone, or of one that is gone from the page in a frame)
    const Frame* f = frame_at(frame_tags_[i].iframe);
    if (f && frame_tags_[i].inner < f->tags.count() && f->tags[frame_tags_[i].inner] == i + 1) continue;
    frame_tags_[i] = {iframe, inner};
    font_parts_.clear();   // (the list that has the fonts under this number is made anew)
    return i + 1;
  }
  return kNoFrameTag;
}

Page::Frame* Page::frame_of(uint32_t node, uint32_t* inside) {
  const uint32_t tag = dom::frame_tag_of(node);
  if (tag == 0 || tag > frame_tags_.count()) return nullptr;
  Frame* f = frame_at(frame_tags_[tag - 1].iframe);
  if (!f || !f->page) return nullptr;
  *inside = dom::framed_serial(frame_tags_[tag - 1].inner, node);
  return f;
}

void Page::into_frame(const Frame& frame, int32_t* x, int32_t* y) const {
  paint::Affine back;
  if (!frame.placed || !(frame.fixed ? paint::Affine::translation(scroll_.x, scroll_.y) * frame.place : frame.place).invert(&back)) return;
  const double fx = back.x_of(*x, *y), fy = back.y_of(*x, *y);
  const auto whole = [](double v) {
    const double bounded = v > -1e8 ? (v < 1e8 ? v : 1e8) : -1e8;
    const int32_t i = static_cast<int32_t>(bounded);
    return static_cast<double>(i) > bounded ? i - 1 : i;
  };
  *x = whole(fx) + frame.page->scroll_.x;
  *y = whole(fy) + frame.page->scroll_.y;
}

MediaEnvironment Page::frame_media(int32_t width, int32_t height) const {
  MediaEnvironment m = media_;
  m.width = width;
  m.height = height;
  return m;
}

void Page::user_scrolls(bool* x, bool* y) {
  *x = *y = true;
  Style s;
  for (const dom::Node* n : {doc_.document_element(), doc_.body()}) {
    if (!n || !computed_style(n, &s)) continue;
    *x = *x && s.overflow_x != Overflow::Hidden;
    *y = *y && s.overflow_y != Overflow::Hidden;
  }
}

void Page::settle() {
  prune_fullscreen();
  fetch_pending_styles();
  sync_frames();
  objects_.set_now(env_.now_ms());
  objects_.sync(doc_, object_environment(), base_address(), media_, this);
  settled_version_ = doc_.version();
  deliver_object_events();
}

void Page::draw_frames(font::FontSet& fonts) {
  if (frames_.empty()) return;
  List<uint32_t> serials(allocator_);   // (a script of one may take another one away: each is looked up anew)
  for (const UniquePointer<Frame>& f : frames_)
    if (!serials.push_back(f->serial)) [[unlikely]] return note_error("Out of memory drawing the frames of the page");
  for (const uint32_t serial : serials.view()) {
    for (uint32_t tries = 0; tries < 3; ++tries) {
      Frame* f = frame_at(serial);
      if (!f || !f->page || !f->shown || f->width <= 0 || f->height <= 0) break;
      f->page->set_media(frame_media(f->width, f->height));
      f = frame_at(serial);
      if (!f || !f->page) break;
      Page* page = f->page.get();
      if (f->drawn == Frame::Drawn::Picture && f->picture) {
        // Where a script of it, or the fragment of its address, wants it; and no further than it goes.
        paint::ScrollOffset to = page->scroll_;
        (void)page->take_scroll_request(&to);   // (it stays where it is, if not)
        page->set_scroll(f->reach(to));
        if (!page->changed()) break;
      }
      auto picture = UniquePointer<PagePicture>::make(allocator_, allocator_);
      const bool ok = picture && page->render_picture(picture.get(), fonts);
      f = frame_at(serial);
      if (!f || f->page.get() != page) break;
      if (!ok) [[unlikely]] {
        note_error("Out of memory drawing a frame of the page");
        break;
      }
      f->picture = util::move(picture);
      f->drawn = Frame::Drawn::Picture;
    }
  }
}

bool Page::measure_frames(const layout::BoxTree& tree) {
  if (frames_.empty()) return false;
  for (UniquePointer<Frame>& f : frames_) f->shown = false;
  bool again = false;
  for (layout::BoxId id = 0; id < tree.count(); ++id) {
    const layout::Box& b = tree.box(id);
    if (b.kind != layout::BoxKind::Replaced || b.node == 0) continue;
    Frame* f = frame_at(b.node);
    if (!f || !f->page) continue;
    const int32_t w = (b.width - b.border.horizontal() - b.padding.horizontal()).round(), h = (b.height - b.border.vertical() - b.padding.vertical()).round();
    f->shown = w > 0 && h > 0;
    again = again || (f->shown && (w != f->width || h != f->height || f->drawn != Frame::Drawn::Picture));
    f->width = w;
    f->height = h;
  }
  return again;
}

bool Page::frame_picture(uint32_t iframe, paint::FramePicture* out) {
  Frame* f = frame_at(iframe);
  if (!f || !f->page || !f->shown || !f->picture || f->drawn != Frame::Drawn::Picture) return false;
  // What its elements, and those of the pages in its own frames, are called here.
  const auto name = [&](uint32_t inner) {
    uint32_t tag = frame_tag(iframe, inner);
    if (tag != kNoFrameTag && !painter_.set(tag, &f->page->painter_, inner)) [[unlikely]] tag = kNoFrameTag;
    while (f->tags.count() <= inner)
      if (!f->tags.push_back(0)) [[unlikely]] return false;
    f->tags[inner] = static_cast<uint16_t>(tag);
    return true;
  };
  f->tags.clear();
  if (!name(0)) [[unlikely]] return false;
  for (const PagePicture::Frame& inner : f->picture->frames)
    if (!name(inner.tag)) [[unlikely]] return false;
  const dom::Node* html = f->page->doc_.document_element();
  const dom::Node* n = doc_.by_serial(iframe);
  StringView scrolling;
  out->list = &f->picture->list;
  out->scroll = f->page->scroll_;
  out->root = html ? html->serial : 1;
  f->page->user_scrolls(&out->user_x, &out->user_y);
  const bool fixed = n && dom::get_attribute(n, "scrolling", &scrolling) && (scrolling.trimmed().equals_ignore_case("no") || scrolling.trimmed().equals_ignore_case("off"));
  out->user_x = out->user_x && !fixed;
  out->user_y = out->user_y && !fixed;
  return true;
}

uint32_t Page::frame_node(uint32_t iframe, uint32_t node) {
  const Frame* f = frame_at(iframe);
  const uint32_t inner = dom::frame_tag_of(node), tag = f && inner < f->tags.count() ? f->tags[inner] : 0;
  return dom::framed_serial(tag != 0 ? tag : kNoFrameTag, node);
}

bool Page::describe_frames(PagePicture* out) {
  out->frames.clear();
  for (UniquePointer<Frame>& f : frames_) f->placed = false;
  if (frames_.empty()) return true;
  struct Around {   // the groups around what is being read
    paint::Affine matrix;
    paint::IRect clip{-(1 << 28), -(1 << 28), 1 << 29, 1 << 29};
    bool fixed = false;
  };
  List<Around> open(allocator_);
  if (!open.push_back(Around())) [[unlikely]] return false;
  for (uint64_t i = 0; i < out->list.count(); ++i) {
    const paint::Op& op = out->list.op(i);
    using paint::OpKind;
    if (op.kind == OpKind::PopClip || op.kind == OpKind::PopLayer || op.kind == OpKind::PopTransform || op.kind == OpKind::PopFilter) {
      if (open.count() > 1) open.remove_at(open.count() - 1);
      continue;
    }
    Around next = open[open.count() - 1];
    if (op.kind == OpKind::PushClip || op.kind == OpKind::PushClipPath || op.kind == OpKind::PushMask) next.clip = next.clip.intersection(paint::transformed_bounds(next.matrix, op.rect));
    else if (op.kind == OpKind::PushTransform) next.matrix = next.matrix * out->list.transform(op.data, paint::ScrollOffset()), next.fixed = next.fixed || op.data == paint::kWindowTransform;
    else if (op.kind != OpKind::PushLayer && op.kind != OpKind::PushFilter) continue;
    if (!open.push_back(next)) [[unlikely]] return false;
    Frame* f = op.kind == OpKind::PushTransform && op.node != 0 && dom::frame_tag_of(op.node) == 0 ? frame_at(op.node) : nullptr;
    if (!f || !f->picture) continue;
    const paint::ScrollOffset scroll = f->page->scroll_;
    f->place = next.matrix * paint::Affine::translation(scroll.x, scroll.y);
    f->fixed = next.fixed;
    f->placed = true;
    paint::FramePicture shown;
    if (!frame_picture(f->serial, &shown)) continue;
    // The frame scrolls like a box of this page, and so do the boxes in it.
    paint::ScrollArea own = paint::frame_scroll_area(f->serial, {0, 0, op.rect.width, op.rect.height}, shown);
    own.view = paint::transformed_bounds(f->place, own.view);
    own.visible = own.view.intersection(next.clip);
    own.fixed = next.fixed;
    if ((own.max_x > own.min_x || own.max_y > 0) && !out->scroll_areas.push_back(own)) [[unlikely]] return false;
    for (paint::ScrollArea a : f->picture->scroll_areas) {
      const paint::Affine to_page = a.fixed ? f->place : next.matrix;
      a.node = frame_node(f->serial, a.node);
      a.view = paint::transformed_bounds(to_page, a.view);
      a.visible = paint::transformed_bounds(to_page, a.visible).intersection(own.visible);
      a.fixed = next.fixed;
      if (!out->scroll_areas.push_back(a)) [[unlikely]] return false;
    }
    const auto add = [&](uint32_t tag, uint32_t iframe, const SharedPointer<const dom::Document>& document, StringView address) {
      PagePicture::Frame described(allocator_);
      described.tag = tag;
      described.iframe = iframe;
      described.document = document;
      return described.address.assign(address) && out->frames.push_back(util::move(described));
    };
    bool ok = f->tags[0] == kNoFrameTag || add(f->tags[0], f->serial, f->page->own_doc_, f->page->base_address());
    for (const PagePicture::Frame& inner : f->picture->frames)
      if (f->tags[inner.tag] != kNoFrameTag) ok = ok && add(f->tags[inner.tag], frame_node(f->serial, inner.iframe), inner.document, inner.address.view());
    if (!ok) [[unlikely]] return false;
  }
  return true;
}

// The fonts of the picture: the page's own, with those of the pages in its frames. The same list as long as nothing changes: who draws starts anew with each.
bool Page::merge_fonts(PagePicture* out) {
  out->fonts = web_fonts_.list();
  List<FontPart> parts(allocator_);
  bool foreign = false;
  if (!parts.push_back({0, web_fonts_.list()})) [[unlikely]] return false;
  for (const UniquePointer<Frame>& f : frames_) {
    if (!f->placed || !f->picture->fonts || f->tags[0] == kNoFrameTag) continue;
    foreign = true;
    if (!parts.push_back({f->serial, f->picture->fonts})) [[unlikely]] return false;
  }
  if (!foreign) {
    font_parts_.clear();
    merged_fonts_.reset();
    return true;
  }
  bool same = merged_fonts_ && parts.count() == font_parts_.count();
  for (uint64_t i = 0; same && i < parts.count(); ++i) same = parts[i].scope == font_parts_[i].scope && parts[i].list.get() == font_parts_[i].list.get();
  if (!same) {
    auto merged = SharedPointer<font::WebFontList>::make(allocator_, allocator_);
    if (!merged) [[unlikely]] return false;
    for (const FontPart& part : parts) {
      if (!part.list) continue;
      for (uint64_t i = 0; i < part.list->faces.count(); ++i) {
        const uint32_t inner = i < part.list->scopes.count() ? part.list->scopes[i] : 0;
        const uint32_t scope = part.scope == 0 ? 0 : dom::frame_tag_of(frame_node(part.scope, dom::framed_serial(inner, 0)));
        if (!merged->faces.push_back(part.list->faces[i]) || !merged->scopes.push_back(static_cast<uint16_t>(scope))) [[unlikely]] return false;
      }
    }
    merged_fonts_ = merged;
    font_parts_.clear();
    for (FontPart& part : parts)
      if (!font_parts_.push_back(util::move(part))) [[unlikely]] return false;
  }
  out->fonts = merged_fonts_;
  return true;
}

// The Frame record of an <iframe> (made when there is none yet; it loads at the next sync_frames()). Null when the window has as many as it can have.
Page::Frame* Page::frame_record(uint32_t frame_serial) {
  if (Frame* f = frame_at(frame_serial)) return f;
  if (depth_ >= kMaxFrameDepth || root()->frame_count() >= kMaxFrames) return nullptr;
  auto fresh = UniquePointer<Frame>::make(allocator_, *this, frame_serial, allocator_);
  if (!fresh || !frames_.push_back(util::move(fresh))) [[unlikely]] return nullptr;
  return frames_[frames_.count() - 1].get();
}

// Following a link in a frame: the frame shows the page.
void Page::frame_navigate(uint32_t frame_serial, StringView address) {
  dom::Node* n = doc_.by_serial(frame_serial);
  if (!n) return;
  if (Frame* f = frame_record(frame_serial)) {
    f->reload = true;
    f->post = false;
  }
  dom::remove_attribute(n, "srcdoc");
  dom::set_attribute(n, "src", address);
  doc_.touch();
}

// A form posted into a frame: the frame shows the answer to the request.
void Page::frame_post(uint32_t frame_serial, StringView address, StringView content_type, StringView body) {
  dom::Node* n = doc_.by_serial(frame_serial);
  Frame* f = n ? frame_record(frame_serial) : nullptr;
  if (!f) return;
  f->reload = true;
  f->post = true;
  f->post_type.assign(content_type);
  f->post_body.assign(body);
  dom::remove_attribute(n, "srcdoc");
  dom::set_attribute(n, "src", address);
  doc_.touch();
}

// The <iframe> named `name` in this page or the frames of it. False when there is none.
bool Page::find_named_frame(StringView name, Page** owner, uint32_t* serial) {
  for (uint32_t i = 1; i <= doc_.node_count(); ++i) {
    dom::Node* n = doc_.by_serial(i);
    StringView v;
    if (!n || !n->is_tag("iframe") || !dom::is_connected(n)) continue;
    bool named = dom::get_attribute(n, "name", &v) && v.equals(name);
    for (uint64_t k = 0; !named && k < frames_.count(); ++k) {   // (or the page in it called itself that: window.name = ...)
      if (frames_[k]->serial != n->serial || !frames_[k]->page || !frames_[k]->page->bindings_) continue;
      String own(allocator_);
      frames_[k]->page->engine_->vm().reset_instruction_count();
      if (frames_[k]->page->bindings_->call_hook("__window_name", nullptr, 0, &own)) named = own.view().equals(name);
    }
    if (named) {
      *owner = this;
      *serial = n->serial;
      return true;
    }
  }
  for (uint64_t i = 0; i < frames_.count(); ++i)
    if (frames_[i]->page && frames_[i]->page->find_named_frame(name, owner, serial)) return true;
  return false;
}

// Where the answer of a form goes: the window the `target` names (a GET when `content_type` is null, else a POST of `body`). False when the browser could not open
// the window that was asked for (the caller then goes there in this one).
bool Page::window_named(StringView name) {
  if (!bindings_) {
    StringView v;
    dom::Node* iframe = parent_ ? parent_->doc_.by_serial(frame_serial_) : nullptr;
    return iframe && dom::get_attribute(iframe, "name", &v) && v.equals(name);
  }
  String own(allocator_);
  engine_->vm().reset_instruction_count();
  return bindings_->call_hook("__window_name", nullptr, 0, &own) && own.view().equals(name);
}

bool Page::send_to_target(StringView target, StringView address, const char* content_type, StringView body, bool noopener) {
  const bool post = content_type != nullptr;
  Page* owner = nullptr;
  uint32_t serial = 0;
  if (target.empty() || target.equals_ignore_case("_self")) {
    owner = this;
  } else if (target.equals_ignore_case("_top")) {
    owner = root();
  } else if (target.equals_ignore_case("_parent")) {
    owner = parent_ ? parent_ : this;
  } else if (target.equals_ignore_case("_blank")) {
    return post ? env_.open_window_post(address, "_blank", StringView(content_type), body, noopener) : env_.open_window(address, "_blank", noopener);
  } else {
    for (Page* p = this; p && !owner; p = p->parent_)   // (a window that calls itself that: this one or one around it)
      if (!target.empty() && p->window_named(target)) owner = p;
    if (!owner && !root()->find_named_frame(target, &owner, &serial))
      return post ? env_.open_window_post(address, target, StringView(content_type), body, noopener) : env_.open_window(address, target, noopener);   // (a window of that name)
  }
  if (serial == 0) {   // a whole window: the page itself, or the top of the frames
    if (owner == this) {
      if (post) env_.navigate_post(address, StringView(content_type), body);
      else env_.navigate(address, false);
    } else if (owner->parent_) {   // (a page that is itself a frame is shown by the page around it)
      owner->parent_->deliver_frame(owner->frame_serial_, address, content_type, body);
    } else if (post) {
      owner->env_.navigate_post(address, StringView(content_type), body);
    } else {
      owner->env_.navigate(address, false);
    }
    return true;
  }
  owner->deliver_frame(serial, address, content_type, body);
  return true;
}

void Page::deliver_frame(uint32_t frame_serial, StringView address, const char* content_type, StringView body) {
  if (content_type) frame_post(frame_serial, address, StringView(content_type), body);
  else frame_navigate(frame_serial, address);
}

// An <iframe> left the document. Its page goes with it, unless a script of another window holds objects of its script: then the page is kept, with nothing
// running in it (its media paused, no timers, no drawing), so that those objects go on working. An <iframe> that comes back is a new window either way.
void Page::retire_frame(UniquePointer<Frame> frame) {
  if (!frame) return;
  for (uint64_t i = 0; i < frame_windows_.count(); ++i)
    if (frame_windows_[i].port == frame->serial) {
      frame_windows_.remove_at(i);
      break;
    }
  if (!frame->page || !frame->page->lent_objects_ || !frame->page->bindings_) return;
  frame->page->bindings_->call_hook("__page_detached", nullptr, 0);
  frame->page->flush_errors();
  if (detached_frames_.count() >= kMaxDetachedFrames) detached_frames_.remove_at(0);   // (the oldest goes: a page that makes frame after frame does not keep them all)
  detached_frames_.push_back(util::move(frame));
}

// As far as this from the window a lazy frame or picture is loaded, so that it is there when somebody scrolls to it (what Chromium has for a fast connection).
static constexpr double kLazyDistance = 1250;

namespace {

struct Area {
  double left, top, right, bottom;
  // Cut down to `to` with `margin` around it. False if nothing is left (an edge that touches counts, and so does a box without a size).
  bool cut(const Area& to, double margin) {
    left = left > to.left - margin ? left : to.left - margin;
    top = top > to.top - margin ? top : to.top - margin;
    right = right < to.right + margin ? right : to.right + margin;
    bottom = bottom < to.bottom + margin ? bottom : to.bottom + margin;
    return left <= right && top <= bottom;
  }
  Area mapped(const paint::Affine& m) const {
    const double xs[4] = {m.x_of(left, top), m.x_of(right, top), m.x_of(left, bottom), m.x_of(right, bottom)};
    const double ys[4] = {m.y_of(left, top), m.y_of(right, top), m.y_of(left, bottom), m.y_of(right, bottom)};
    Area r{xs[0], ys[0], xs[0], ys[0]};
    for (uint32_t i = 1; i < 4; ++i) {
      r.left = xs[i] < r.left ? xs[i] : r.left, r.right = xs[i] > r.right ? xs[i] : r.right;
      r.top = ys[i] < r.top ? ys[i] : r.top, r.bottom = ys[i] > r.bottom ? ys[i] : r.bottom;
    }
    return r;
  }
};

}  // namespace

// Is the box of an element in what the window shows, or not far from it? Goes out through the boxes that clip it and the frames around this page. By the last
// layout: no page is laid out for this. Without a box (display: none) it is nowhere.
bool Page::near_window(uint32_t serial) {
  Page* page = this;
  Area area{};
  for (bool inside = false;; inside = true) {
    const BoxRect* box = page->geometry_ready_ ? page->geometry_.find(serial) : nullptr;
    const dom::Node* n = page->doc_.by_serial(serial);
    if (!box || !n) return false;
    const auto area_of = [&](const BoxRect& r) {
      const NodeBox b = page->bounds_of(r.place, {r.x, r.y, r.width, r.height});
      return Area{b.x, b.y, b.x + b.width, b.y + b.height};
    };
    const bool in_window = box->window;
    if (!inside) area = area_of(*box);
    Style style;
    bool absolute = page->computed_style(n, &style) && style.position == Position::Absolute;
    for (const dom::Node* a = n->parent; a && a->is_element(); a = a->parent) {
      const BoxRect* around = page->geometry_.find(a->serial);
      if (!around || around->window != in_window) continue;
      const Position position = page->computed_style(a, &style) ? style.position : Position::Static;
      if (absolute && position == Position::Static) continue;   // (what is placed absolutely is not cut off by a box it is not placed in)
      absolute = position == Position::Absolute;
      if (!around->clips) continue;
      bool scrolls = false;
      for (const paint::ScrollArea& s : page->scroll_areas_) scrolls = scrolls || (s.node == a->serial && (s.max_x > s.min_x || s.max_y > 0));
      if (!area.cut(area_of(*around), scrolls ? kLazyDistance : 0)) return false;
    }
    const double x = in_window ? 0 : page->scroll_.x, y = in_window ? 0 : page->scroll_.y;
    if (!area.cut({x, y, x + page->media_.width, y + page->media_.height}, kLazyDistance)) return false;
    if (!page->parent_) return true;
    const Frame* around = page->parent_->frame_at(page->frame_serial_);
    if (!around || !around->placed) return false;
    area = Area{area.left - x, area.top - y, area.right - x, area.bottom - y}.mapped(around->place);
    serial = around->serial;
    page = page->parent_;
  }
}

void Page::look_for_lazy() {
  List<uint32_t> waiting(allocator_);
  if (!objects_.waiting_images(&waiting)) [[unlikely]] note_error("Out of memory looking for the pictures near the window");
  for (const uint32_t serial : waiting.view())
    if (near_window(serial)) objects_.image_due(serial);
  // (while the decoded pictures take much of their room, those far from the window may give theirs back; the near ones are decoded again)
  if (objects_.pictures_crowded()) {
    List<uint32_t> shown(allocator_);
    if (!objects_.shown_images(&shown)) [[unlikely]] note_error("Out of memory looking for the pictures far from the window");
    for (const uint32_t serial : shown.view()) objects_.set_image_far(serial, !near_window(serial));
  }
  for (const UniquePointer<Frame>& f : frames_) {
    if (f->waiting) f->due = f->due || near_window(f->serial);
    if (f->page && f->shown) f->page->look_for_lazy();
  }
}

// Makes the pages of the <iframe>s that are new or whose address changed, forgets those that are gone. (They are drawn when this page is.)
bool Page::sync_frames() {
  List<dom::Node*> found(allocator_);
  for (uint32_t serial = 1; serial <= doc_.node_count(); ++serial) {
    dom::Node* n = doc_.by_serial(serial);
    if (n && n->is_tag("iframe") && dom::is_connected(n) && !found.push_back(n)) [[unlikely]] note_error("Out of memory looking for the frames of the page");
  }
  for (uint64_t i = 0; i < frames_.count();) {   // (in the order they were made: of the frames that are kept without their <iframe>, the oldest go first)
    if (const dom::Node* n = doc_.by_serial(frames_[i]->serial); n && dom::is_connected(n)) {
      ++i;
      continue;
    }
    UniquePointer<Frame> gone = util::move(frames_[i]);
    frames_.remove_at(i);
    if (gone->page) painter_.forget(&gone->page->painter_);
    gone->picture.reset();
    retire_frame(util::move(gone));
  }
  List<uint32_t> loaded(allocator_);
  for (uint64_t k = 0; k < found.count(); ++k) {
    dom::Node* n = found[k];
    String key(allocator_), html(allocator_), address(allocator_);
    dom::Encoding frame_charset = dom::Encoding::Utf8;
    StringView srcdoc, src;
    if (dom::get_attribute(n, "srcdoc", &srcdoc)) {
      key.assign("srcdoc:");
      key.append(srcdoc);
    } else if (dom::get_attribute(n, "src", &src) && !src.trimmed().empty() && !src.trimmed().equals_ignore_case("about:blank")) {
      if (src.trimmed().starts_with("data:")) key.assign(src.trimmed());
      else if (!resolve(src.trimmed(), &key)) key.assign("about:blank");
    } else {
      key.assign("about:blank");
    }
    Frame* f = frame_at(n->serial);
    // (HTML: an <iframe> for the page it is in, or for one around that, stays empty - it would be in there again without end. Unless a link was followed in it.)
    if (!(f && (f->reload || f->key.view().equals(key.view()))) && !key.view().starts_with("srcdoc:") && !key.view().starts_with("data:") && !key.view().equals("about:blank") &&
        holds_address(key.view())) key.assign("about:blank");
    // (not for what a link, a form or a script points the frame to, nor without scripts, where it would tell the server how far somebody reads)
    StringView loading;
    const bool lazy = scripts_enabled_ && layout_fonts_ && !(f && (f->reload || f->due)) && !key.view().equals("about:blank") && dom::get_attribute(n, "loading", &loading) &&
                      loading.equals_ignore_case("lazy");
    const bool loaded_already = f && f->key.view().equals(key.view()) && !f->reload && f->page;
    if (f) f->waiting = lazy && !loaded_already, f->due = false;
    if (lazy && !loaded_already) {
      if (f && f->page) {
        if (f->page->doc_.version() != f->page->settled_version_) f->page->settle();
        continue;
      }
      key.assign("about:blank");
    }
    if (loaded_already) {
      if (f->page->doc_.version() != f->page->settled_version_) f->page->settle();
      continue;
    }
    if (!f) f = frame_record(n->serial);
    if (!f) continue;
    drop_frame_page(*f);
    f->reload = false;
    f->waiting = lazy;
    f->key.assign(key.view());
    if (key.view().starts_with("srcdoc:")) {
      html.assign(srcdoc);
      address.assign(address_.view());
    } else if (key.view().starts_with("data:")) {
      ByteBuffer bytes(allocator_);
      String type(allocator_);
      address.assign(address_.view());
      if (decode_data_url(allocator_, key.view(), &bytes, &type)) html.assign(StringView(bytes.view()));
    } else if (key.view().equals("about:blank")) {
      address.assign("about:blank");
    } else {
      address.assign(key.view());
      bool got;
      if (f->post) {   // the answer to a form that was posted into the frame
        FetchOptions options;
        options.method = "POST";
        options.url = key.view();
        String headers(allocator_);
        headers.assign("Content-Type: ");
        headers.append(f->post_type.view());
        headers.append("\r\n");
        options.headers = headers.view();
        options.body = text_as_bytes(f->post_body.view());
        options.mode = FetchOptions::Mode::Navigate;
        options.credentials = FetchOptions::Credentials::Include;
        options.page_address = address_.view();
        options.now_ms = env_.now_ms();
        NetResponse response(allocator_);
        got = env_.http_request(options, &response) && response.status >= 200 && response.status < 400 && html.assign(StringView(response.body.view()));
        if (got && !response.url.empty()) address.assign(response.url.view());
      } else {
        got = fetch_text_via_sw(key.view(), "iframe", 1u << 20, &html);
      }
      f->post = false;
      f->post_body.clear();
      if (!got) {
        html.assign("<p>This frame could not be loaded.</p>");
      } else {   // (the bytes are read the way a browser reads a page: by a byte order mark or a <meta>)
        String decoded(allocator_);
        dom::decode_document(text_as_bytes(html.view()), StringView(), &decoded, &frame_charset);
        html = util::move(decoded);
      }
    }
    StringView sandbox;
    const bool sandboxed = dom::get_attribute(n, "sandbox", &sandbox) && !sandbox.contains("allow-scripts");
    // As large as it is on the page (nothing, when it does not show); a little narrower than the page where nobody can tell.
    MediaEnvironment media = media_;
    if (media.width > 16 * 8 * 2) media.width -= 6 * 8;
    if (layout_fonts_) {
      double rect[8] = {};
      if (!node_rect(n, rect)) rect[4] = rect[5] = 0;
      f->width = static_cast<int32_t>(rect[4] + 0.5);
      f->height = static_cast<int32_t>(rect[5] + 0.5);
      f->shown = f->width > 0 && f->height > 0;
      media = frame_media(f->width, f->height);
    }
    f->page = UniquePointer<Page>::make(allocator_, allocator_, f->env, address.view(), media, scripts_enabled_ && !sandboxed);
    if (!f->page) continue;
    f->page->set_script_limits(instruction_limit_, memory_limit_);
    f->page->set_layout_fonts(layout_fonts_);
    f->page->set_parent(this, n->serial, depth_ + 1);
    f->page->set_visible(!hidden_);
    f->page->set_character_set(frame_charset);
    if (key.view().starts_with("srcdoc:")) f->page->outer_base_.assign(base_address());
    f->page->load(html.view());
    f->page->settle();
    if (!f->waiting) loaded.push_back(n->serial);
  }
  for (uint64_t i = 0; i < loaded.count(); ++i)
    if (dom::Node* n = doc_.by_serial(loaded[i])) fire(n, "load", false);
  return loaded.count() > 0;
}

// --- Messages ----------------------------------------------------------------------------------------------------------------------

// --- Windows, message ports, broadcasts and storage events ---------------------------------------------------------------------------

namespace {

// Calls `visit` with each number of a comma separated list ("1,2,3").
template <class F>
void each_number(StringView list, F&& visit) {
  StringView rest = list, token;
  while (rest.next_token(',', &token)) {
    uint32_t v = 0;
    bool ok = !token.empty();
    for (const char c : token) {
      if (c < '0' || c > '9') ok = false;
      else v = v * 10 + static_cast<uint32_t>(c - '0');
    }
    if (ok) visit(v);
  }
}

}  // namespace

Page* Page::find_window(uint32_t id) {
  if (window_id_ == id) return this;
  if (Page* p = find_worker_window(id)) return p;
  for (uint64_t i = 0; i < frames_.count(); ++i) {
    if (!frames_[i]->page) continue;
    if (Page* p = frames_[i]->page->find_window(id)) return p;
  }
  for (uint64_t i = 0; i < detached_frames_.count(); ++i) {   // (a frame that left the document, kept for the objects other windows hold)
    if (!detached_frames_[i]->page) continue;
    if (Page* p = detached_frames_[i]->page->find_window(id)) return p;
  }
  return nullptr;
}

uint32_t Page::frame_window_id(uint32_t iframe_serial) {
  for (uint64_t i = 0; i < frame_windows_.count(); ++i)
    if (frame_windows_[i].port == iframe_serial) return frame_windows_[i].window;   // (the same number each time, also before the frame has been loaded)
  const uint32_t id = root()->next_window_id_++;
  frame_windows_.push_back(PortHome{iframe_serial, id});
  return id;
}

const String& Page::storage_origin() {
  if (worker_owner_) return worker_owner_->storage_origin();   // (a worker is of the origin of its page, also when its script came from a blob: or data: address)
  if (storage_origin_.empty()) {
    WebUrl url(allocator_);
    if (WebUrl::parse(allocator_, address_.view(), nullptr, &url) && !url.is_file()) {
      url.origin(&storage_origin_);
    } else {
      storage_origin_.assign("file://");   // (a page from the file system has an opaque origin; its storage is kept apart per file)
      storage_origin_.append(address_.view());
    }
  }
  return storage_origin_;
}

void Page::cookie_get(String* out) {
  WebUrl url(allocator_);
  if (!WebUrl::parse(allocator_, address_.view(), nullptr, &url) || !(url.scheme.equals("http") || url.scheme.equals("https"))) return;
  env_.cookies().header_for(url, env_.now_ms(), CookieJar::Site::SameSite, true, out);
}

void Page::cookie_set(StringView text) {
  WebUrl url(allocator_);
  if (!WebUrl::parse(allocator_, address_.view(), nullptr, &url) || !(url.scheme.equals("http") || url.scheme.equals("https"))) return;
  env_.cookies().store(text, url, env_.now_ms(), true);
}

void Page::cookie_details(StringView target, String* out) {
  WebUrl page_url(allocator_), url(allocator_);
  if (!WebUrl::parse(allocator_, address_.view(), nullptr, &page_url) || !(page_url.scheme.equals("http") || page_url.scheme.equals("https"))) return;
  if (target.empty()) url = static_cast<WebUrl&&>(page_url);
  else {
    if (!WebUrl::parse(allocator_, target, &page_url, &url) || !page_url.same_origin(url)) return;
  }
  List<CookieJar::Cookie> list(allocator_);
  env_.cookies().list_for_script(url, env_.now_ms(), &list);
  for (uint64_t i = 0; i < list.count(); ++i) {
    const CookieJar::Cookie& c = list[i];
    out->append(c.name.view());
    out->push_back('\t');
    out->append(c.value.view());
    out->push_back('\t');
    out->append(c.domain.view());
    out->push_back('\t');
    out->append(c.path.view());
    out->push_back('\t');
    out->append_int(c.expires_ms);
    out->push_back('\t');
    out->append_uint(c.secure ? 1 : 0);
    out->push_back('\t');
    out->append_uint(c.same_site);
    out->push_back('\t');
    out->append_uint(c.partitioned ? 1 : 0);
    out->push_back('\t');
    out->append_uint(c.host_only ? 1 : 0);
    out->push_back('\n');
  }
}

bool Page::cookie_write(StringView text) {
  WebUrl url(allocator_);
  if (!WebUrl::parse(allocator_, address_.view(), nullptr, &url) || !(url.scheme.equals("http") || url.scheme.equals("https"))) return false;
  return env_.cookies().store(text, url, env_.now_ms(), true);
}

// --- Web Workers ----------------------------------------------------------------------------------------------------------------
//
// A dedicated worker is a hidden Page of its own, as a service worker is: a script engine with everything the page's scripts have (fetch, XMLHttpRequest,
// streams, URL, Blob, crypto, IndexedDB, message ports, WebAssembly, modules ...), turned into a DedicatedWorkerGlobalScope by worker_prelude(), which takes
// `window`, `document` and the other things of a document away. The other choice - a bare engine with a prelude of its own, which is what this was - starts in
// a few milliseconds and a megabyte, but every interface had to be written a second time and most were missing or approximate, and libraries that pick their code
// path by what the scope offers went wrong. This way a worker costs what a frame with scripts costs to start and to keep (the preludes of a page without the
// drawing ones are compiled and run again for it: in the sanitizer build of the host tests about 0.4 s and some tens of megabytes each, so a page may have
// kMaxWorkers of them) and behaves like the page does. The worker runs on the thread of its page, between the page's tasks: worker_pump() gives it its messages
// and its timers, each task under the page's own script budget, so a worker that never returns is stopped like a page's script is and says so with an error event.

// What a worker asks of the browser: the page that owns it answers, and there is no window to move or to draw in.
class Page::WorkerEnv final : public IPageEnvironment {
 public:
  explicit WorkerEnv(Page& owner) : owner_(owner) {}
  bool fetch_text(StringView address, uint64_t limit, String* text) override { return owner_.env_.fetch_text(address, limit, text); }
  bool fetch_bytes(StringView address, uint64_t limit, ByteBuffer* out) override { return owner_.env_.fetch_bytes(address, limit, out); }
  // (the request names the worker's address: its origin decides)
  bool fetch_element(const ElementFetch& request, ByteBuffer* out, bool* cors_same_origin) override { return owner_.env_.fetch_element(request, out, cors_same_origin); }
  bool fetch_script(const ElementFetch& request, String* text, bool* cors_same_origin) override { return owner_.env_.fetch_script(request, text, cors_same_origin); }
  UniquePointer<IVideoClip> open_video(UniquePointer<ByteBuffer> data) override { return owner_.env_.open_video(util::move(data)); }
  UniquePointer<IVideoClip> open_audio(UniquePointer<ByteBuffer> data) override { return owner_.env_.open_audio(util::move(data)); }
  UniquePointer<media::IByteSource> open_source(StringView address) override { return owner_.env_.open_source(address); }
  UniquePointer<IVideoClip> open_video_source(UniquePointer<media::IByteSource> source) override { return owner_.env_.open_video_source(util::move(source)); }
  UniquePointer<IVideoClip> open_audio_source(UniquePointer<media::IByteSource> source) override { return owner_.env_.open_audio_source(util::move(source)); }
  void navigate(StringView, bool) override {}
  void set_hash(StringView) override {}
  void reload() override {}
  void history_go(int32_t) override {}
  uint32_t history_length() override { return 1; }
  void push_state(StringView, StringView, bool, bool) override {}
  void alert(StringView) override {}
  bool confirm(StringView) override { return false; }
  void scroll_to(int32_t, int32_t) override {}
  uint64_t now_ms() override { return owner_.env_.now_ms(); }
  uint64_t monotonic_us() override { return owner_.env_.monotonic_us(); }
  void console(int level, StringView text) override {   // (what a worker logs is in the console of its page)
    String line(owner_.allocator_);
    line.append("[worker] ");
    line.append(text);
    owner_.env_.console(level, line.view());
  }
  CacheStore* cache_store() override { return &owner_.cache_store(); }
  StorageHub& local_storage_hub() override { return owner_.env_.local_storage_hub(); }
  StorageHub& session_storage_hub() override { return owner_.env_.session_storage_hub(); }
  PageHub& page_hub() override { return owner_.env_.page_hub(); }
  uint64_t tab_id() override { return owner_.env_.tab_id(); }
  CookieJar& cookies() override { return owner_.env_.cookies(); }
  // (through the page: the service worker in charge of the page answers the requests of its workers too)
  bool http_request(const FetchOptions& options, NetResponse* response) override { return owner_.http_request(options, response); }
  void http_answered(const NetResponse& response) override { owner_.env_.http_answered(response); }
  UniquePointer<IWebSocket> open_websocket(StringView url, StringView protocols, StringView origin, String* error) override {
    return owner_.env_.open_websocket(url, protocols, origin, error);
  }

 private:
  Page& owner_;
};

struct Page::WorkerRuntime {
  struct Event {
    explicit Event(allocators::IAllocator& a) : text(a), ports(a) {}
    uint32_t kind = 0;
    String text, ports;
  };
  WorkerRuntime(Page& owner, uint32_t worker_id) : env(owner), id(worker_id), name(owner.allocator_), events(owner.allocator_) {}
  WorkerEnv env;
  uint32_t id;
  String name;
  List<Event> events;      // what it said: messages, errors, its closing
  bool closed = false, close_told = false;
  UniquePointer<Page> page;   // (last: destroyed first)
  void add_event(uint32_t kind, StringView text, StringView ports) {
    if (events.count() >= 4096) return;   // (a page that never listens does not make the worker's messages pile up without end)
    Event e(name.allocator());
    e.kind = kind;
    e.text.assign(text);
    e.ports.assign(ports);
    events.push_back(util::move(e));
  }
};

uint32_t Page::worker_start(StringView source, StringView url, StringView name, bool module, String* error) {
  if (workers_.count() >= kMaxWorkers) {
    error->assign("Too many workers are running.");
    return 0;
  }
  if (worker_depth_ >= 3) {
    error->assign("Workers are nested too deeply.");
    return 0;
  }
  auto runtime = UniquePointer<WorkerRuntime>::make(allocator_, *this, next_worker_);
  if (!runtime || !runtime->name.assign(name)) {
    error->assign("Out of memory.");
    return 0;
  }
  runtime->page = UniquePointer<Page>::make(allocator_, allocator_, runtime->env, url, media_, true);
  if (!runtime->page) {
    error->assign("Out of memory.");
    return 0;
  }
  Page& scope = *runtime->page;
  scope.worker_owner_ = this;
  scope.worker_runtime_ = runtime.get();
  scope.worker_depth_ = worker_depth_ + 1;
  scope.window_id_ = root()->next_window_id_++;
  scope.set_layout_fonts(layout_fonts_);                        // (its canvases draw text with them and with the fonts of its own `fonts`)
  scope.set_script_limits(instruction_limit_, memory_limit_);   // (a task of a worker may run as long, and the worker hold as much, as a task of its page)
  if (!scope.load("<!doctype html><html><head></head><body></body></html>") || !scope.start_engine()) {
    error->assign("The script engine could not be started.");
    return 0;
  }
  const uint32_t id = next_worker_++;
  if (!workers_.push_back(util::move(runtime))) {
    error->assign("Out of memory.");
    return 0;
  }
  if (engine_) scope.engine_->vm().set_skew(engine_->vm().skew());
  scope.run_dedicated_worker(source, module);   // (an error in the script is the worker's error event)
  return id;
}

// (a worker has a number like a frame's window has: message ports are sent to it by that)
Page* Page::find_worker_window(uint32_t id) {
  for (uint64_t i = 0; i < workers_.count(); ++i)
    if (Page* p = workers_[i]->page ? workers_[i]->page->find_window(id) : nullptr) return p;
  return nullptr;
}

void Page::run_dedicated_worker(StringView source, bool module) {
  if (!bindings_) return;
  if (module) {   // (the module loader of the page: static imports are read and linked now, the module runs as a task)
    using Arg = DomBindings::HookArg;
    const Arg args[2] = {Arg::of(address_.view()), Arg::of(source)};
    bindings_->call_hook("__worker_module", args, 2);
  } else {
    String problem(allocator_);
    if (!engine_->run(source, &problem, nullptr)) {
      if (engine_->compile_failed()) {   // (the script never ran: nothing in the scope could hear of it)
        note_error(problem.view());
        worker_scope_fail(problem.view(), true, StringView());
      } else {
        script_error(problem.view());
      }
    }
  }
  flush_errors();
}

// An error of a script that no listener was running for (a script as it starts, a timer): an error event of the window (window.onerror). In a worker it is
// one of the scope, and then of the Worker object in the page.
void Page::script_error(StringView text) {
  if (bindings_ && engine_) {
    script::Vm& vm = engine_->vm();
    if (vm.halted()) {   // (a script that was stopped for running too long: the scope can hear of it once the engine is usable again)
      vm.recover();
      vm.reset_instruction_count();
    }
    if (bindings_->fire_error(text)) return;   // (window.onerror returned true: the page handled it, and it is not reported)
  }
  note_error(text);
}

bool Page::worker_runtime_closed() const { return worker_runtime_ && worker_runtime_->closed; }

StringView Page::worker_scope_name() { return worker_runtime_ ? worker_runtime_->name.view() : StringView(); }

void Page::worker_scope_post(StringView message, StringView ports) {
  if (!worker_runtime_) return;   // (what a worker posts in the task that closes it still arrives: nothing of it runs after that task)
  claim_ports(ports, worker_owner_->window_id_);
  worker_runtime_->add_event(0, message, ports);
}

void Page::worker_scope_fail(StringView text, bool unusable, StringView filename) {
  if (worker_runtime_) worker_runtime_->add_event(unusable ? 3 : 1, text, filename);   // (an error has no ports: the place is the file's)
}

void Page::worker_scope_close() {
  if (worker_runtime_) worker_runtime_->closed = true;   // (worker_pump() tells the page, after what the worker said before)
}

// A blob: address the worker was handed names a Blob of the page that made it (or of the page that made that one).
bool Page::worker_scope_blob(StringView address, String* wire) {
  for (Page* owner = worker_owner_; owner; owner = owner->worker_owner_) {
    if (!owner->bindings_) continue;
    const DomBindings::HookArg args[1] = {DomBindings::HookArg::of(address)};
    wire->clear();
    if (owner->bindings_->call_hook("__blob_wire", args, 1, wire) && !wire->empty()) return true;
  }
  return false;
}

void Page::worker_post(uint32_t id, StringView message, StringView ports) {
  for (uint64_t i = 0; i < workers_.count(); ++i) {
    WorkerRuntime* w = workers_[i].get();
    if (w->id != id || w->closed) continue;
    claim_ports(ports, w->page->window_id_);
    String origin(allocator_);
    page_origin(&origin);
    w->page->queue_window_message(message, origin.view(), window_id_, ports);
  }
}

void Page::worker_terminate(uint32_t id) {
  for (uint64_t i = 0; i < workers_.count(); ++i)
    if (workers_[i]->id == id) {
      workers_.remove_at(i);
      return;
    }
}

void Page::worker_pump() {
  // The worker's clock is its page's: where the page's timers are run ahead of the wall clock (a test, a page loaded in one go), the worker's are too.
  const double now = engine_ ? engine_->vm().clock_ms() : static_cast<double>(env_.now_ms());
  for (uint64_t i = 0; i < workers_.count(); ++i) {
    WorkerRuntime* w = workers_[i].get();
    if (!w->closed && w->page->engine_) {
      if (engine_) w->page->engine_->vm().set_skew(engine_->vm().skew());
      w->page->run_due_timers(now);
      w->page->load_canvas_fonts();
      // (a worker draws nothing, but its pictures are fetched and decoded as a page's are: createImageBitmap of a Blob waits for one)
      if (w->page->doc_.version() != w->page->settled_version_) w->page->settle();
    }
    if (w->closed && !w->close_told) {
      w->close_told = true;
      w->add_event(2, StringView(), StringView());
    }
  }
}

bool Page::worker_next_event(uint32_t* id, uint32_t* kind, String* text, String* ports) {
  for (uint64_t i = 0; i < workers_.count(); ++i) {
    WorkerRuntime* w = workers_[i].get();
    if (w->events.count() == 0) continue;
    *id = w->id;
    *kind = w->events[0].kind;
    text->assign(w->events[0].text.view());
    ports->assign(w->events[0].ports.view());
    w->events.remove_at(0);
    return true;
  }
  return false;
}

IWebSocket* Page::socket_of(uint32_t id) {
  for (uint64_t i = 0; i < sockets_.count(); ++i)
    if (sockets_[i].id == id) return sockets_[i].socket.get();
  return nullptr;
}

uint32_t Page::ws_open(StringView url, StringView protocols, String* error) {
  if (sockets_.count() >= 64) {
    error->assign("Too many WebSockets are open.");
    return 0;
  }
  String origin(allocator_);
  page_origin(&origin);
  UniquePointer<IWebSocket> opened = env_.open_websocket(url, protocols, origin.view(), error);
  if (!opened) return 0;
  Socket s;
  s.id = next_socket_++;
  s.socket = util::move(opened);
  const uint32_t id = s.id;
  if (!sockets_.push_back(util::move(s))) {
    error->assign("Out of memory.");
    return 0;
  }
  return id;
}

int Page::ws_state(uint32_t id) {
  IWebSocket* ws = socket_of(id);
  if (!ws) return 3;
  ws->poll();
  switch (ws->state()) {
    case IWebSocket::State::Connecting: return 0;
    case IWebSocket::State::Open: return 1;
    case IWebSocket::State::Closing: return 2;
    default: return 3;
  }
}

bool Page::ws_send(uint32_t id, bool text, ConstByteView data) {
  IWebSocket* ws = socket_of(id);
  return ws && ws->send(text, data);
}

void Page::ws_close(uint32_t id, uint16_t code, StringView reason) {
  if (IWebSocket* ws = socket_of(id)) ws->close(code, reason);
}

bool Page::ws_receive(uint32_t id, bool* text, ByteBuffer* data) {
  IWebSocket* ws = socket_of(id);
  if (!ws) return false;
  ws->poll();
  return ws->receive(text, data);
}

void Page::ws_info(uint32_t id, String* protocol, uint16_t* code, String* reason, bool* opened) {
  IWebSocket* ws = socket_of(id);
  if (!ws) return;
  protocol->assign(ws->protocol());
  *code = ws->close_code();
  reason->assign(ws->close_reason());
  *opened = ws->opened();
}

void Page::ws_release(uint32_t id) {
  for (uint64_t i = 0; i < sockets_.count(); ++i)
    if (sockets_[i].id == id) {
      sockets_.remove_at(i);
      return;
    }
}

uint32_t Page::rtc_create(StringView ice_servers, String* error) {
  IRtcService* rtc = env_.rtc_service();
  if (!rtc) {
    error->assign("NotSupportedError: This browser cannot make peer connections");
    return 0;
  }
  const uint32_t id = rtc->create(ice_servers, error);
  if (id != 0 && !rtc_ids_.push_back(id)) {
    rtc->release(id);
    error->assign("OperationError: Out of memory");
    return 0;
  }
  return id;
}

bool Page::rtc_op(uint32_t id, StringView name, StringView a, StringView b, ConstByteView bytes, int64_t n1, int64_t n2, String* out) {
  if (id == 0) {   // the microphone: asked for in the name of the page's origin
    IRtcService* service = env_.rtc_service();
    if (!service) {
      out->assign("NotFoundError: Requested device not found");
      return false;
    }
    String origin(allocator_);
    page_origin(&origin);
    if (name.equals("source_close")) {   // (only the page's own microphones)
      bool owned = false;
      for (const uint32_t known : rtc_sources_) owned = owned || known == static_cast<uint32_t>(n1);
      if (!owned) return true;
    }
    const bool ok = service->op(0, name, a, origin.view(), bytes, n1, n2, out);
    if (ok && name.equals("mic_open")) {
      uint64_t handle = 0;
      if (out->view().parse_uint(&handle) && rtc_sources_.count() < 16) rtc_sources_.push_back(static_cast<uint32_t>(handle));
    } else if (name.equals("source_close")) {
      for (uint64_t i = 0; i < rtc_sources_.count(); ++i)
        if (rtc_sources_[i] == static_cast<uint32_t>(n1)) {
          rtc_sources_.remove_at(i);
          break;
        }
    }
    return ok;
  }
  bool mine = false;
  for (const uint32_t known : rtc_ids_) mine = mine || known == id;   // (a page can only touch its own connections)
  if (mine && n2 != 0 && (name.equals("setsender") || name.equals("addtrack"))) {   // ... and give them its own microphones
    bool owned = false;
    for (const uint32_t known : rtc_sources_) owned = owned || known == static_cast<uint32_t>(n2);
    if (!owned) {
      out->assign("InvalidStateError: The track is not this page's");
      return false;
    }
  }
  IRtcService* rtc = env_.rtc_service();
  if (!mine || !rtc) {
    out->assign("InvalidStateError: The connection is gone");
    return false;
  }
  return rtc->op(id, name, a, b, bytes, n1, n2, out);
}

void Page::rtc_release(uint32_t id) {
  for (uint64_t i = 0; i < rtc_ids_.count(); ++i)
    if (rtc_ids_[i] == id) {
      rtc_ids_.remove_at(i);
      if (IRtcService* rtc = env_.rtc_service()) rtc->release(id);
      return;
    }
}

void Page::page_origin(String* out) {
  if (worker_owner_) return worker_owner_->page_origin(out);
  WebUrl url(allocator_);
  if (WebUrl::parse(allocator_, address_.view(), nullptr, &url)) url.origin(out);
  else out->append("null");
}

void Page::claim_ports(StringView ports, uint32_t window) {
  Page* top = root();
  each_number(ports, [&](uint32_t id) { top->move_port(id, window); });
}

bool Page::post_window_message(uint32_t target_window, StringView target_origin, StringView payload, StringView ports) {
  Page* target = root()->find_window(target_window);
  if (!target) return false;
  String mine(allocator_), theirs(allocator_);
  page_origin(&mine);
  target->page_origin(&theirs);
  if (target_origin.equals("/")) {
    if (!theirs.equals(mine.view())) return true;   // (a message for the wrong origin is dropped without a word)
  } else if (!target_origin.equals("*")) {
    WebUrl wanted(allocator_);
    String wanted_origin(allocator_);
    if (!WebUrl::parse(allocator_, target_origin, nullptr, &wanted)) return false;
    wanted.origin(&wanted_origin);
    if (!theirs.equals(wanted_origin.view())) return true;
  }
  claim_ports(ports, target->window_id_);
  target->queue_window_message(payload, mine.view(), window_id_, ports);
  return true;
}

bool Page::window_request(uint32_t target_window, StringView request, String* reply) {
  Page* target = root()->find_window(target_window);
  if (!target || target == this || !target->start_engine() || !target->bindings_) return false;   // (a page without scripts of its own has no engine until something asks)
  const DomBindings::HookArg args[1] = {DomBindings::HookArg::of(request)};
  reply->clear();
  target->engine_->vm().reset_instruction_count();   // (each request is a task of its own for the script that answers it)
  target->lent_objects_ = true;
  return target->bindings_->call_hook("__window_serve", args, 1, reply) && !reply->empty();
}

void Page::queue_window_message(StringView payload, StringView origin, uint32_t source, StringView ports) {
  if (messages_.count() >= 256) return;
  Message m(allocator_);
  m.payload.assign(payload);
  m.origin.assign(origin);
  m.source = source;
  m.ports.assign(ports);
  messages_.push_back(util::move(m));
}

void Page::queue_port_message(uint32_t port, StringView payload, StringView ports) {
  if (messages_.count() >= 256) return;
  Message m(allocator_);
  m.to_port = true;
  m.port = port;
  m.payload.assign(payload);
  m.ports.assign(ports);
  messages_.push_back(util::move(m));
}

uint32_t Page::new_port_pair() {
  Page* top = root();
  const uint32_t first = top->next_port_;
  top->next_port_ += 2;
  top->port_homes_.push_back(PortHome{first, window_id_});
  top->port_homes_.push_back(PortHome{first + 1, window_id_});
  return first;
}

void Page::move_port(uint32_t port, uint32_t window) {
  Page* top = root();
  for (uint64_t i = 0; i < top->port_homes_.count(); ++i) {
    if (top->port_homes_[i].port == port) {
      top->port_homes_[i].window = window;
      return;
    }
  }
  top->port_homes_.push_back(PortHome{port, window});
}

void Page::post_port_message(uint32_t port, StringView payload, StringView ports) {
  Page* top = root();
  constexpr uint32_t kBridge = 0xFFFFFFFFu;   // (the home of a port that was moved to a service worker or a document: the hub carries what is posted to it)
  for (uint64_t i = 0; i < top->port_homes_.count(); ++i) {
    if (top->port_homes_[i].port != port) continue;
    if (top->port_homes_[i].window == kBridge) break;
    Page* target = top->find_window(top->port_homes_[i].window);
    if (!target) return;
    claim_ports(ports, target->window_id_);
    target->queue_port_message(port, payload, ports);
    return;
  }
  if (ServiceWorkerHub* hub = service_workers()) hub->port_message(sw_client_, sw_worker_, port, payload, ports);
}

void Page::broadcast(StringView channel, StringView payload) {
  HubEvent e(allocator_);
  e.kind = HubEvent::Kind::Broadcast;
  e.source = hub_id_;
  e.origin.assign(storage_origin());
  e.name.assign(channel);
  e.first.assign(payload);
  env_.page_hub().post(util::move(e));
}

void Page::storage_changed(bool session, const String* key, const String* old_value, const String* new_value) {
  HubEvent e(allocator_);
  e.kind = HubEvent::Kind::Storage;
  e.source = hub_id_;
  e.group = session ? env_.tab_id() : 0;
  e.origin.assign(storage_origin());
  if (key) e.name.assign(key->view());
  e.key_null = key == nullptr;
  if (old_value) e.first.assign(old_value->view());
  e.old_null = old_value == nullptr;
  if (new_value) e.second.assign(new_value->view());
  e.new_null = new_value == nullptr;
  e.url.assign(address_.view());
  env_.page_hub().post(util::move(e));
}

// The events other pages made for this one: storage changes and broadcast messages.
void Page::poll_hub() {
  if (!bindings_) {
    hub_seen_ = env_.page_hub().serial();
    return;
  }
  HubEvent e(allocator_);
  while (env_.page_hub().next(hub_id_, storage_origin(), &hub_seen_, &e)) {
    using Arg = DomBindings::HookArg;
    if (e.kind == HubEvent::Kind::Storage) {
      if (e.group != 0 && e.group != env_.tab_id()) continue;   // (another tab's sessionStorage)
      const Arg args[5] = {Arg::of(e.group != 0), e.key_null ? Arg::null() : Arg::of(e.name.view()), e.old_null ? Arg::null() : Arg::of(e.first.view()),
                           e.new_null ? Arg::null() : Arg::of(e.second.view()), Arg::of(e.url.view())};
      bindings_->call_hook("__storage_event", args, 5);
    } else {
      const Arg args[2] = {Arg::of(e.name.view()), Arg::of(e.first.view())};
      bindings_->call_hook("__bc_incoming", args, 2);
    }
  }
  flush_errors();
}

void Page::deliver_messages() {
  while (messages_.count() > 0 && bindings_ && !(worker_runtime_ && worker_runtime_closed())) {
    Message m = util::move(messages_[0]);
    messages_.remove_at(0);
    using Arg = DomBindings::HookArg;
    script::Vm& vm = engine_->vm();
    if (vm.halted()) vm.recover();
    vm.reset_instruction_count();   // (each message is a task of its own)
    if (m.to_port) {
      // The port may have been sent on (to a worker, another frame) while this waited: the message follows it.
      Page* top = root();
      uint32_t home = window_id_;
      for (uint64_t i = 0; i < top->port_homes_.count(); ++i)
        if (top->port_homes_[i].port == m.port) home = top->port_homes_[i].window;
      if (home != window_id_ && home != 0xFFFFFFFFu) {   // (not the bridge to a service worker or another document: post_port_message() sent it here on purpose)
        if (Page* target = top->find_window(home)) {
          claim_ports(m.ports.view(), home);
          target->queue_port_message(m.port, m.payload.view(), m.ports.view());
        }
        continue;
      }
      const Arg args[3] = {Arg::of(static_cast<double>(m.port)), Arg::of(m.payload.view()), Arg::of(m.ports.view())};
      bindings_->call_hook("__port_deliver", args, 3);
    } else {
      const Arg args[4] = {Arg::of(m.payload.view()), Arg::of(m.origin.view()), Arg::of(static_cast<double>(m.source)), Arg::of(m.ports.view())};
      bindings_->call_hook("__fire_message", args, 4);
    }
    if (worker_runtime_ && vm.halted()) script_error("Error: the script ran too long");   // (the listener was stopped: nothing could be told to the scope until now)
  }
  messages_.clear();
  flush_errors();
}

}  // namespace browser
