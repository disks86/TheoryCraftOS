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

// The window: location, history, storage, matchMedia, getComputedStyle, animation frames, scrolling, the dialogs, navigator, screen, performance, base64 and URI
// coding, console extras, and the observers pages create (which never report).
#include <initializer_list>
#include "Browser/CacheStore.hpp"
#include "Browser/DomBindingsInternal.hpp"
#include "Browser/Url.hpp"
#include "Browser/WebUrl.hpp"
#include "Script/Compiler.hpp"
#include "Script/TypedArray.hpp"
#include "Utility/Move.hpp"

namespace browser {
namespace bind {

namespace {

#define NATIVE(name) bool name(Vm& vm, const Value& self, const Value* args, uint32_t argc, Value* result)
#define IS(text) k.equals(text)

bool resolve_url(Vm& vm, DomBindings::Impl& c, StringView url, String* out) {
  if (resolve_reference(vm.allocator(), c.host.base_address(), url, out)) return true;
  out->assign(url);
  return true;
}

// --- location --------------------------------------------------------------------------------------------------------------------

bool location_get(Vm& vm, JsObject*, JsString* key, Value* out) {
  DomBindings::Impl& c = impl(vm);
  const StringView k = key->view();
  if (!(IS("href") || IS("protocol") || IS("host") || IS("hostname") || IS("port") || IS("pathname") || IS("search") || IS("hash") || IS("origin"))) return false;
  AddressParts p(vm.allocator());
  split_address(c.host.address(), &p);
  if (IS("href")) *out = str_value(vm, c.host.address());
  else if (IS("protocol")) *out = str_value(vm, p.protocol.view());
  else if (IS("host")) *out = str_value(vm, p.host.view());
  else if (IS("hostname")) *out = str_value(vm, p.hostname.view());
  else if (IS("port")) *out = str_value(vm, p.port.view());
  else if (IS("pathname")) *out = str_value(vm, p.pathname.view());
  else if (IS("search")) *out = str_value(vm, p.search.view());
  else if (IS("hash")) *out = str_value(vm, p.hash.view());
  else *out = str_value(vm, p.origin.view());
  return true;
}

HostClass::Set location_set(Vm& vm, JsObject*, JsString* key, const Value& value) {
  DomBindings::Impl& c = impl(vm);
  const StringView k = key->view();
  if (!(IS("href") || IS("protocol") || IS("host") || IS("hostname") || IS("port") || IS("pathname") || IS("search") || IS("hash"))) return HostClass::Set::NotHandled;
  String text(vm.allocator());
  if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
  if (IS("href")) {
    String url(vm.allocator());
    resolve_url(vm, c, text.view(), &url);
    c.host.navigate(url.view(), false);
    return HostClass::Set::Handled;
  }
  if (IS("hash")) {
    String hash(vm.allocator());
    if (!text.empty() && !text.view().starts_with('#')) hash.push_back('#');
    hash.append(text.view());
    c.host.set_hash(hash.view());
    return HostClass::Set::Handled;
  }
  AddressParts p(vm.allocator());
  split_address(c.host.address(), &p);
  String url(vm.allocator());
  if (IS("pathname")) {
    url.append(p.origin.view());
    if (!text.view().starts_with('/')) url.push_back('/');
    url.append(text.view());
    url.append(p.search.view());
  } else if (IS("search")) {
    url.append(p.origin.view());
    url.append(p.pathname.view());
    if (!text.empty() && !text.view().starts_with('?')) url.push_back('?');
    url.append(text.view());
  } else {
    // protocol, host, hostname, port: rebuilt from the parts
    String protocol(vm.allocator()), host(vm.allocator());
    protocol.assign(p.protocol.view());
    host.assign(p.host.view());
    if (IS("protocol")) {
      protocol.assign(text.view());
      if (!protocol.view().ends_with(':')) protocol.push_back(':');
    } else if (IS("host")) {
      host.assign(text.view());
    } else if (IS("hostname")) {
      host.assign(text.view());
      if (!p.port.empty()) {
        host.push_back(':');
        host.append(p.port.view());
      }
    } else {
      host.assign(p.hostname.view());
      if (!text.empty()) {
        host.push_back(':');
        host.append(text.view());
      }
    }
    url.append(protocol.view());
    url.append("//");
    url.append(host.view());
    url.append(p.pathname.view());
    url.append(p.search.view());
  }
  c.host.navigate(url.view(), false);
  return HostClass::Set::Handled;
}

const HostClass kLocationClass = {"Location", location_get, location_set, nullptr, nullptr};

NATIVE(location_assign) {
  DomBindings::Impl& c = impl(vm);
  String text(vm.allocator()), url(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  resolve_url(vm, c, text.view(), &url);
  c.host.navigate(url.view(), false);
  return true;
}

NATIVE(location_replace) {
  DomBindings::Impl& c = impl(vm);
  String text(vm.allocator()), url(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  resolve_url(vm, c, text.view(), &url);
  c.host.navigate(url.view(), true);
  return true;
}

NATIVE(location_reload) {
  impl(vm).host.reload();
  return true;
}

NATIVE(location_to_string) {
  *result = str_value(vm, impl(vm).host.address());
  return true;
}

// --- history ---------------------------------------------------------------------------------------------------------------------

// history.state: the state of the entry the page is on, parsed from its JSON text (the same object each time until the entry changes).
bool history_get(Vm& vm, JsObject* o, JsString* key, Value* out) {
  if (key->view().equals("length")) {
    *out = num_value(impl(vm).host.history_length());
    return true;
  }
  if (!key->view().equals("state")) return false;
  String json(vm.allocator());
  if (!impl(vm).host.history_state(&json)) {
    *out = Value::make_null();
    return true;
  }
  Value cached_text, cached_value;
  if (vm.get_plain(o, vm.key("__sj"), &cached_text) && cached_text.is_string() && cached_text.as_string()->view().equals(json.view()) && vm.get_plain(o, vm.key("__sv"), &cached_value)) {
    *out = cached_value;
    return true;
  }
  Value parse, parsed;
  const Value text = str_value(vm, json.view());
  if (!vm.get_named(Value::make_object(vm.global()), "__deserialize", &parse) || !Vm::is_callable(parse) || !vm.call(parse, Value(), &text, 1, &parsed)) {
    if (vm.has_exception()) {
      String ignored(vm.allocator());
      vm.take_exception(&ignored);
    }
    parsed = Value::make_null();
  }
  vm.define(o, vm.key("__sj"), text, kWritable);
  vm.define(o, vm.key("__sv"), parsed, kWritable);
  *out = parsed;
  return true;
}

const HostClass kHistoryClass = {"History", history_get, nullptr, nullptr, nullptr, true};

NATIVE(history_back) {
  impl(vm).host.history_go(-1);
  return true;
}
NATIVE(history_forward) {
  impl(vm).host.history_go(1);
  return true;
}
NATIVE(history_go) {
  double d = 0;
  if (argc > 0 && !vm.to_number(args[0], &d)) return false;
  if (d != d) d = 0;
  if (d == 0) impl(vm).host.reload();
  else impl(vm).host.history_go(static_cast<int32_t>(d));
  return true;
}

// pushState(state, title, url) and replaceState: the state is serialized (to text, so that the entry can outlive the page and the state can hold dates, nested
// objects ...), the address must be of the same origin as the page.
bool state_impl(Vm& vm, const Value& self, const Value* args, uint32_t argc, bool replace) {
  DomBindings::Impl& c = impl(vm);
  if (!self.is_object()) return true;
  Value serialize, text;
  const Value state = arg_at(args, argc, 0);
  bool has_state = !state.is_undefined();
  String json(vm.allocator());
  if (has_state) {
    if (!vm.get_named(Value::make_object(vm.global()), "__serialize", &serialize) || !Vm::is_callable(serialize)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "history state cannot be saved");
    if (!vm.call(serialize, Value(), &state, 1, &text)) return false;
    if (!arg_text(vm, text, &json)) return false;
    if (json.size() > (2u << 20)) [[unlikely]] return throw_dom(vm, "DataCloneError", "Failed to execute 'pushState' on 'History': The state object is too large.");
  }
  String resolved(vm.allocator());
  const Value url = arg_at(args, argc, 2);
  if (!url.is_nullish()) {
    String target(vm.allocator());
    if (!arg_text(vm, url, &target)) return false;
    WebUrl base(vm.allocator()), next(vm.allocator()), relative_to(vm.allocator());
    if (WebUrl::parse(vm.allocator(), c.host.address(), nullptr, &base)) {
      const bool based = WebUrl::parse(vm.allocator(), c.host.base_address(), nullptr, &relative_to);
      if (!WebUrl::parse(vm.allocator(), target.view(), based ? &relative_to : &base, &next)) [[unlikely]] return throw_dom(vm, "SecurityError", "Failed to execute 'pushState' on 'History': A history state object with URL cannot be created.");
      const bool same_origin = base.is_file() ? (next.is_file() && base.path.equals(next.path.view())) : base.same_origin(next);
      if (!same_origin || !next.username.equals(base.username.view()) || !next.password.equals(base.password.view())) [[unlikely]]
        return throw_dom(vm, "SecurityError", "Failed to execute 'pushState' on 'History': A history state object with a URL of another origin cannot be created.");
      next.serialize(&resolved);
    } else {
      resolve_url(vm, c, target.view(), &resolved);
    }
  } else {
    resolved.assign(c.host.address());
  }
  c.host.push_state(resolved.view(), json.view(), has_state, replace);
  return true;
}
NATIVE(history_push_state) { return state_impl(vm, self, args, argc, false); }
NATIVE(history_replace_state) { return state_impl(vm, self, args, argc, true); }

// --- storage ---------------------------------------------------------------------------------------------------------------------

StorageArea* area_of(JsObject* o) { return static_cast<StorageArea*>(o->host_data); }

bool storage_method(StringView k) { return IS("getItem") || IS("setItem") || IS("removeItem") || IS("clear") || IS("key") || IS("constructor") || IS("toString"); }

// Tells the other pages of the origin that a key changed (key null: the whole area was cleared).
void storage_notify(Vm& vm, JsObject* o, const String* key, const String* old_value, const String* new_value) {
  DomBindings::Impl& c = impl(vm);
  c.host.storage_changed(o == c.session_storage, key, old_value, new_value);
}

// Sets a value and reports the change, if it is one. False after throwing (the quota).
bool storage_put(Vm& vm, JsObject* o, StringView key, StringView value) {
  StorageArea* a = area_of(o);
  String existing(vm.allocator());
  String old_copy(vm.allocator()), key_copy(vm.allocator()), value_copy(vm.allocator());
  const bool had = a->get(key, &existing);
  if (had) old_copy.assign(existing);
  if (had && old_copy.view().equals(value)) return true;
  if (!a->set(key, value)) [[unlikely]] return throw_dom(vm, "QuotaExceededError", "Failed to execute 'setItem' on 'Storage': Setting the value exceeded the quota.");
  key_copy.assign(key);
  value_copy.assign(value);
  storage_notify(vm, o, &key_copy, had ? &old_copy : nullptr, &value_copy);
  return true;
}

bool storage_get(Vm& vm, JsObject* o, JsString* key, Value* out) {
  const StringView k = key->view();
  if (k.empty() || storage_method(k) || (k.size() > 1 && k[0] == '_' && k[1] == '_')) return false;
  if (IS("length")) {
    *out = num_value(area_of(o)->count());
    return true;
  }
  String v(vm.allocator());
  if (area_of(o)->get(k, &v)) {
    *out = str_value(vm, v);
    return true;
  }
  return false;
}

HostClass::Set storage_set(Vm& vm, JsObject* o, JsString* key, const Value& value) {
  const StringView k = key->view();
  if (k.empty() || storage_method(k) || IS("length") || (k.size() > 1 && k[0] == '_' && k[1] == '_')) return HostClass::Set::NotHandled;
  String text(vm.allocator());
  if (!arg_text(vm, value.is_undefined() ? str_value(vm, "undefined") : value, &text)) [[unlikely]] return HostClass::Set::Threw;
  return storage_put(vm, o, k, text.view()) ? HostClass::Set::Handled : HostClass::Set::Threw;
}

// Removes a key and reports it.
void storage_drop(Vm& vm, JsObject* o, StringView key) {
  StorageArea* a = area_of(o);
  String existing(vm.allocator());
  if (!a->get(key, &existing)) return;
  String old_copy(vm.allocator()), key_copy(vm.allocator());
  old_copy.assign(existing);
  key_copy.assign(key);
  a->remove(key);
  storage_notify(vm, o, &key_copy, &old_copy, nullptr);
}

bool storage_remove(Vm& vm, JsObject* o, JsString* key, bool* deleted) {
  storage_drop(vm, o, key->view());
  *deleted = true;
  return true;
}

void storage_keys(Vm& vm, JsObject* o, JsObject* keys) {
  for (uint32_t i = 0; i < area_of(o)->count(); ++i) vm.array_push(keys, str_value(vm, area_of(o)->key(i)));
}

const HostClass kStorageClass = {"Storage", storage_get, storage_set, storage_remove, storage_keys};

JsObject* this_storage(Vm& vm, const Value& self) {
  if (self.is_object() && self.as_object()->host == &kStorageClass) return self.as_object();
  vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  return nullptr;
}

NATIVE(storage_get_item) {
  JsObject* o = this_storage(vm, self);
  String key(vm.allocator());
  if (!o || !arg_text(vm, arg_at(args, argc, 0), &key)) return false;
  String v(vm.allocator());
  *result = area_of(o)->get(key.view(), &v) ? str_value(vm, v) : Value::make_null();
  return true;
}

NATIVE(storage_set_item) {
  JsObject* o = this_storage(vm, self);
  String key(vm.allocator()), value(vm.allocator());
  if (!o) return false;
  if (argc < 2) [[unlikely]] {
    String message(vm.allocator());
    message.append("Failed to execute 'setItem' on 'Storage': 2 arguments required, but only ");
    message.append_uint(argc);
    message.append(" present.");
    return vm.throw_error(ErrorKind::TypeError, message.view());
  }
  if (!arg_text(vm, args[0], &key)) return false;
  JsString* s;
  if (!vm.to_string(args[1], &s)) return false;
  value.assign(s->view());
  return storage_put(vm, o, key.view(), value.view());
}

NATIVE(storage_remove_item) {
  JsObject* o = this_storage(vm, self);
  String key(vm.allocator());
  if (!o || !arg_text(vm, arg_at(args, argc, 0), &key)) return false;
  storage_drop(vm, o, key.view());
  return true;
}

NATIVE(storage_clear) {
  JsObject* o = this_storage(vm, self);
  if (!o) return false;
  const bool had_any = area_of(o)->count() > 0;
  area_of(o)->clear();
  if (had_any) storage_notify(vm, o, nullptr, nullptr, nullptr);
  return true;
}

NATIVE(storage_key) {
  JsObject* o = this_storage(vm, self);
  double d;
  if (!o || !vm.to_number(arg_at(args, argc, 0), &d)) return false;
  *result = d >= 0 && d < area_of(o)->count() ? str_value(vm, area_of(o)->key(static_cast<uint32_t>(d))) : Value::make_null();
  return true;
}

// --- Window functions ----------------------------------------------------------------------------------------------------------

NATIVE(win_get_computed_style) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* n = node_of(arg_at(args, argc, 0));
  if (!n || !n->is_element()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'getComputedStyle' on 'Window': parameter 1 is not of type 'Element'.");
  uint32_t pseudo = 0;   // getComputedStyle(element, '::before')
  String which(vm.allocator());
  if (argc > 1 && !args[1].is_undefined() && !args[1].is_null() && arg_text(vm, args[1], &which)) {
    const StringView w = which.view();
    if (w.equals_ignore_case("::before") || w.equals_ignore_case(":before")) pseudo = static_cast<uint32_t>(PseudoElement::Before);
    else if (w.equals_ignore_case("::after") || w.equals_ignore_case(":after")) pseudo = static_cast<uint32_t>(PseudoElement::After);
  }
  *result = make_computed_style(c, n, pseudo);
  return true;
}

NATIVE(win_request_animation_frame) {
  if (!Vm::is_callable(arg_at(args, argc, 0))) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "requestAnimationFrame needs a function");
  const Value stamp = num_value(vm.clock_ms());
  *result = num_value(vm.add_timer(args[0], 16, -1, &stamp, 1));
  return true;
}

NATIVE(win_cancel_animation_frame) {
  double id;
  if (!vm.to_number(arg_at(args, argc, 0), &id)) return false;
  vm.clear_timer(id);
  return true;
}

NATIVE(win_queue_microtask) {
  if (!Vm::is_callable(arg_at(args, argc, 0))) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "queueMicrotask needs a function");
  vm.enqueue_microtask(args[0]);
  return true;
}

// What scrollTo() and scrollBy() are given: (x, y), or { left, top }. What is missing stays as it is.
bool scroll_arguments(Vm& vm, const Value* args, uint32_t argc, double* x, double* y) {
  const Value a0 = arg_at(args, argc, 0);
  if (!a0.is_object()) return (argc < 1 || vm.to_number(a0, x)) && (argc < 2 || vm.to_number(args[1], y));
  Value v;
  if (!vm.get_named(a0, "left", &v) || (!v.is_undefined() && !vm.to_number(v, x))) return false;
  return vm.get_named(a0, "top", &v) && (v.is_undefined() || vm.to_number(v, y));
}

NATIVE(win_scroll_to) {
  DomBindings::Impl& c = impl(vm);
  double x = c.scroll_x, y = c.scroll_y;
  if (!scroll_arguments(vm, args, argc, &x, &y)) return false;
  scroll_window(c, x, y);
  return true;
}

NATIVE(win_scroll_by) {
  DomBindings::Impl& c = impl(vm);
  double x = 0, y = 0;
  if (!scroll_arguments(vm, args, argc, &x, &y)) return false;
  const auto finite = [](double v) { return v - v == 0 ? v : 0; };
  scroll_window(c, c.scroll_x + finite(x), c.scroll_y + finite(y));
  return true;
}

NATIVE(win_confirm) {
  String text(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  *result = bool_value(impl(vm).host.confirm(text.view()));
  return true;
}

NATIVE(win_prompt) {
  *result = Value::make_null();
  return true;
}

NATIVE(win_do_nothing) { return true; }

// __rect(element): [x, y, width, height, content width, content height, padding left, padding top] of its box on the page (CSS pixels from the top left of the
// document), or null if it has none.
NATIVE(node_page_rect) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  double r[8];
  if (!n || !impl(vm).host.node_rect(n, r)) {
    *result = Value::make_null();
    return true;
  }
  JsObject* a = vm.new_array();
  for (double v : r) vm.array_push(a, num_value(v));
  *result = Value::make_object(a);
  return true;
}

// __bounds(element): [x, y, width, height] of the rectangle it takes up on the page as it is drawn, transforms included; null if it has no box.
NATIVE(node_page_bounds) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  IDomHost::NodeBox b;
  if (!n || !impl(vm).host.node_bounds(n, &b)) {
    *result = Value::make_null();
    return true;
  }
  JsObject* a = vm.new_array();
  *result = Value::make_object(a);
  for (const double v : {b.x, b.y, b.width, b.height}) vm.array_push(a, num_value(v));
  return true;
}

NATIVE(node_clips_native) {   // (IntersectionObserver: does an ancestor's box cut its targets off? From the boxes, not the style: no style is worked out)
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  *result = num_value(n ? impl(vm).host.node_clips(n) : -1);
  return true;
}

// __worker_import_source(address): [text, CORS-same-origin] of a script that a classic worker's importScripts() asks for (HTML, "fetch a classic worker-imported
// script": no-cors, credentials included, destination script), or null for a network error: a failed request, a status that is not 2xx, or a type that is not
// JavaScript. Of another origin the answer is opaque, and those checks look at what it really was (NetResponse::unsafe_status), wherever it came from: the
// network, a service worker that fetched it, or the Cache API it was kept in. Its text goes only to the prelude, which runs it with its errors muted.
// An opaque answer out of a cache entry that a build before kept without them (NetResponse::unsafe_unverified) is checked against the network once, past the
// service worker: what that says is kept in the entry (CacheStore::verify) and checked; when the network cannot be had, it is a network error as before.
NATIVE(worker_import_source) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  String address(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &address)) return false;
  FetchOptions options;
  options.url = address.view();
  options.mode = FetchOptions::Mode::NoCors;
  options.credentials = FetchOptions::Credentials::Include;
  options.page_address = c.host.address();
  options.now_ms = vm.host() ? vm.host()->now_ms() : 0;
  NetResponse response(vm.allocator());
  *result = Value::make_null();
  if (!c.host.http_request(options, &response)) return true;
  c.host.http_answered(response);
  uint32_t status = response.opaque ? response.unsafe_status : response.status;
  StringView type = response.unsafe_content_type.view();
  if (!response.opaque && !header_value(response.headers.view(), "Content-Type", &type)) type = StringView();
  NetResponse fresh(vm.allocator());
  if (response.opaque && response.unsafe_unverified) {
    FetchOptions again = options;
    again.skip_service_worker = true;
    if (!c.host.http_request(again, &fresh)) return true;   // (no network: refused, as an answer with no known status is)
    c.host.http_answered(fresh);
    status = fresh.opaque ? fresh.unsafe_status : fresh.status;
    type = fresh.opaque ? fresh.unsafe_content_type.view() : StringView();
    if (!fresh.opaque && !header_value(fresh.headers.view(), "Content-Type", &type)) type = StringView();
    String origin(vm.allocator());
    c.host.page_origin(&origin);
    (void)c.host.cache_store().verify(origin.view(), address.view(), status, type);   // (kept, so this is asked once; false if the worker kept it elsewhere)
  }
  if (status < 200 || status > 299 || (!type.empty() && !is_script_type(type))) return true;
  JsObject* pair = vm.new_array(2);
  *result = Value::make_object(pair);
  vm.array_push(pair, str_value(vm, StringView(response.body.view())));
  vm.array_push(pair, bool_value(element_answer_clean(response)));
  return true;
}

// __classic_script_source(address): [text, CORS-same-origin] of a classic script element's src, fetched without CORS like the parser's scripts; null if it
// failed.
NATIVE(classic_script_source) {
  (void)self;
  String address(vm.allocator()), text(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &address)) return false;
  bool clean = false;
  if (!impl(vm).host.fetch_classic_script(address.view(), &text, &clean)) {
    *result = Value::make_null();
    return true;
  }
  JsObject* pair = vm.new_array(2);
  *result = Value::make_object(pair);
  vm.array_push(pair, str_value(vm, text.view()));
  vm.array_push(pair, bool_value(clean));
  return true;
}

// __run_classic_script(text, address, muted): runs a classic script element's text as a script of its own: an error in it (a syntax error too) is placed at
// `address` and a line and column of it, and is muted when `muted` (a script of another origin that was not CORS-same-origin). Throws what it threw.
NATIVE(run_classic_script) {
  (void)self;
  String text(vm.allocator()), address(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text) || !arg_text(vm, arg_at(args, argc, 1), &address)) return false;
  const uint32_t script = vm.add_script(address.view(), Vm::to_boolean(arg_at(args, argc, 2)));
  return script::run_script_text(vm, text.view(), script, result);
}

// __error_site(thrown): [address, line, column, muted] of the place `thrown` was thrown from, when it is what was thrown last; otherwise (and without an
// argument) of the place the script that is running now is at. Null when neither is in a script (the host's own code alone).
NATIVE(error_site) {
  (void)self;
  Vm::ThrowSite site;
  if (argc == 0 || !vm.site_of(args[0], &site) || site.script == 0) site = vm.current_site();
  if (site.script == 0) {
    *result = Value::make_null();
    return true;
  }
  JsObject* place = vm.new_array(4);
  *result = Value::make_object(place);
  vm.array_push(place, str_value(vm, vm.script_url(site.script)));
  vm.array_push(place, num_value(site.line));
  vm.array_push(place, num_value(site.column));
  vm.array_push(place, bool_value(vm.script_muted(site.script)));
  return true;
}

NATIVE(layout_ready_native) {
  (void)self; (void)args; (void)argc;
  *result = bool_value(impl(vm).host.layout_ready());
  return true;
}

// --- document.fonts: __font_set(index, family, descriptors, sources), __font_remove(index), __font_state(source), __font_store(source, Uint8Array or null) -----------

NATIVE(font_set) {
  (void)self;
  double index;
  String family(vm.allocator()), descriptors(vm.allocator()), sources(vm.allocator());
  if (!vm.to_number(arg_at(args, argc, 0), &index) || !arg_text(vm, arg_at(args, argc, 1), &family) || !arg_text(vm, arg_at(args, argc, 2), &descriptors) || !arg_text(vm, arg_at(args, argc, 3), &sources)) return false;
  *result = bool_value(index >= 0 && index < 1e6 && impl(vm).host.font_face_set(static_cast<uint32_t>(index), family.view(), descriptors.view(), sources.view()));
  return true;
}

NATIVE(font_remove) {
  (void)self;
  double index;
  if (!vm.to_number(arg_at(args, argc, 0), &index)) return false;
  *result = bool_value(index >= 0 && index < 1e6 && impl(vm).host.font_face_remove(static_cast<uint32_t>(index)));
  return true;
}

NATIVE(font_state) {
  (void)self;
  String source(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &source)) return false;
  *result = num_value(impl(vm).host.font_source_state(source.view()));
  return true;
}

NATIVE(font_store) {
  (void)self;
  String source(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &source)) return false;
  ArrayView<uint8_t> bytes;
  const Value data = arg_at(args, argc, 1);
  if (!data.is_nullish() && !typed_array_bytes(data, &bytes)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The data of a font must be a Uint8Array");
  *result = bool_value(impl(vm).host.font_source_store(source.view(), ConstByteView(bytes.data(), bytes.size())));
  return true;
}

// --- navigation: what the Navigation API and window.open() need from the browser ----------------------------------------------------

NATIVE(set_hidden) {
  (void)self;
  impl(vm).page_hidden = argc > 0 && args[0].is_bool() && args[0].u.boolean;
  *result = Value();
  return true;
}

// __history_entries(): JSON text {"index":n,"entries":[{"key","id","url","state","nav"}]}, or null without a session history.
NATIVE(history_entries) {
  (void)self; (void)args; (void)argc;
  String json(vm.allocator());
  int64_t index = -1;
  if (!impl(vm).host.history_entries(&json, &index)) {
    *result = Value::make_null();
    return true;
  }
  String text(vm.allocator());
  text.append("{\"index\":");
  text.append_int(index);
  text.append(",\"entries\":");
  text.append(json.view());
  text.append("}");
  *result = str_value(vm, text.view());
  return true;
}

// __nav_state(text | null): the Navigation API's state of the current entry.
NATIVE(nav_state) {
  (void)self;
  String text(vm.allocator());
  const bool has = argc > 0 && !args[0].is_nullish();
  if (has && !arg_text(vm, args[0], &text)) return false;
  impl(vm).host.set_navigation_state(text.view(), has);
  *result = Value();
  return true;
}

NATIVE(nav_go_key) {
  (void)self;
  double key = 0;
  if (argc > 0 && !vm.to_number(args[0], &key)) return false;
  if (key >= 1) impl(vm).host.history_go_to_key(static_cast<uint64_t>(key));
  *result = Value();
  return true;
}

// __open_window(url, target, noopener): true if the browser opened a window.
NATIVE(open_window) {
  (void)self;
  String url(vm.allocator()), target(vm.allocator());
  if (argc > 0 && !arg_text(vm, args[0], &url)) return false;
  if (argc > 1 && !arg_text(vm, args[1], &target)) return false;
  const bool noopener = argc > 2 && args[2].is_bool() && args[2].u.boolean;
  *result = bool_value(impl(vm).host.open_window(url.view(), target.view(), noopener));
  return true;
}

NATIVE(close_window) {
  (void)self; (void)args; (void)argc;
  impl(vm).host.close_window();
  *result = Value();
  return true;
}


NATIVE(win_structured_clone) {
  Value json;
  if (!vm.get_named(Value::make_object(vm.global()), "JSON", &json)) return false;
  Value text;
  const Value v = arg_at(args, argc, 0);
  Value stringify, parse;
  if (!vm.get_named(json, "stringify", &stringify) || !vm.call(stringify, json, &v, 1, &text)) return false;
  if (text.is_undefined()) [[unlikely]] return throw_dom(vm, "DataCloneError", "The object could not be cloned.");
  if (!vm.get_named(json, "parse", &parse)) return false;
  return vm.call(parse, json, &text, 1, result);
}

// --- Base64 and URIs ---------------------------------------------------------------------------------------------------------------

const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

NATIVE(win_btoa) {
  String text(vm.allocator()), out(vm.allocator());
  JsString* source;
  if (!vm.to_string(arg_at(args, argc, 0), &source)) return false;
  if (vm.string_kind(source) == 2) {   // text: each character is a byte (Latin-1); anything above 255 is an error
    const uint16_t* wide = vm.string_wide(source);
    for (uint32_t i = 0; wide && i < source->units; ++i) {
      if (wide[i] > 255) [[unlikely]] return throw_dom(vm, "InvalidCharacterError", "The string to be encoded contains characters outside of the Latin1 range.");
      text.push_back(static_cast<char>(wide[i]));
    }
  } else {
    text.assign(source->view());
  }
  const StringView s = text.view();
  for (uint64_t i = 0; i < s.size(); i += 3) {
    const uint32_t b0 = static_cast<uint8_t>(s[i]), b1 = i + 1 < s.size() ? static_cast<uint8_t>(s[i + 1]) : 0, b2 = i + 2 < s.size() ? static_cast<uint8_t>(s[i + 2]) : 0;
    const uint32_t n = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(kBase64[(n >> 18) & 63]);
    out.push_back(kBase64[(n >> 12) & 63]);
    out.push_back(i + 1 < s.size() ? kBase64[(n >> 6) & 63] : '=');
    out.push_back(i + 2 < s.size() ? kBase64[n & 63] : '=');
  }
  *result = str_value(vm, out.view());
  return true;
}

NATIVE(win_atob) {
  String text(vm.allocator()), out(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  String clean(vm.allocator());   // (forgiving-base64 decode: white space goes, a length of 0 mod 4 may end in one or two '=', 1 mod 4 and any other '=' are errors)
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (ch != ' ' && ch != '\n' && ch != '\t' && ch != '\r' && ch != '\f') clean.push_back(ch);
  }
  if (clean.size() % 4 == 0) {
    for (int k = 0; k < 2 && clean.size() && clean[clean.size() - 1] == '='; ++k) clean.truncate(clean.size() - 1);
  }
  if (clean.size() % 4 == 1) [[unlikely]] return throw_dom(vm, "InvalidCharacterError", "The string to be decoded is not correctly encoded.");
  text.assign(clean.view());
  uint32_t buffer = 0;
  int bits = 0;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    int v = -1;
    for (int k = 0; k < 64 && v < 0; ++k)
      if (kBase64[k] == ch) v = k;
    if (v < 0) [[unlikely]] return throw_dom(vm, "InvalidCharacterError", "The string to be decoded is not correctly encoded.");
    buffer = (buffer << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
    }
  }
  *result = Value::make_string(vm.new_binary_string(out.view()));   // (bytes: every character is 0..255)
  return true;
}

// Throws a URIError (an Error with the message when that class is not there).
bool throw_uri_error(Vm& vm, const char* message) {
  Value ctor;
  if (vm.get_named(Value::make_object(vm.global()), "URIError", &ctor) && Vm::is_callable(ctor)) {
    Value text = Value::make_string(vm.new_string(message));
    Value error;
    if (vm.construct(ctor, &text, 1, &error)) [[unlikely]] return vm.throw_value(error);
    return false;
  }
  return vm.throw_error(ErrorKind::Error, message);
}

bool uri_encode(Vm& vm, const Value* args, uint32_t argc, Value* result, const char* keep) {
  String text(vm.allocator()), out(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  static const char kHex[] = "0123456789ABCDEF";
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (static_cast<uint8_t>(ch) == 0xED && i + 1 < text.size() && static_cast<uint8_t>(text[i + 1]) >= 0xA0) [[unlikely]] return throw_uri_error(vm, "URI malformed");   // (a lone surrogate)
    bool plain = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
    for (const char* p = keep; *p && !plain; ++p) plain = *p == ch;
    if (plain) {
      out.push_back(ch);
    } else {
      out.push_back('%');
      out.push_back(kHex[(static_cast<uint8_t>(ch) >> 4) & 15]);
      out.push_back(kHex[static_cast<uint8_t>(ch) & 15]);
    }
  }
  *result = str_value(vm, out.view());
  return true;
}
NATIVE(win_encode_uri_component) { return uri_encode(vm, args, argc, result, "-_.!~*'()"); }
NATIVE(win_encode_uri) { return uri_encode(vm, args, argc, result, "-_.!~*'();/?:@&=+$,#"); }

bool uri_decode(Vm& vm, const Value* args, uint32_t argc, Value* result, const char* keep_encoded) {
  String text(vm.allocator()), out(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  auto hex = [](char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; };
  for (uint64_t i = 0; i < text.size(); ++i) {
    if (text[i] != '%') {
      out.push_back(text[i]);
      continue;
    }
    if (i + 2 >= text.size() || hex(text[i + 1]) < 0 || hex(text[i + 2]) < 0) [[unlikely]] return throw_uri_error(vm, "URI malformed");
    const char decoded = static_cast<char>(hex(text[i + 1]) * 16 + hex(text[i + 2]));
    bool keep = false;
    for (const char* p = keep_encoded; *p && !keep; ++p) keep = *p == decoded;
    if (keep) out.append(text.view().substr(i, 3));
    else out.push_back(decoded);
    i += 2;
  }
  *result = str_value(vm, out.view());
  return true;
}
NATIVE(win_decode_uri_component) { return uri_decode(vm, args, argc, result, ""); }
NATIVE(win_decode_uri) { return uri_decode(vm, args, argc, result, ";/?:@&=+$,#"); }

// --- performance -----------------------------------------------------------------------------------------------------------------

NATIVE(performance_now) {
  Value origin;
  vm.get_named(Value::make_object(vm.global()), "__time_origin", &origin);
  *result = num_value(vm.clock_ms() - (origin.is_number() ? origin.u.number : 0));
  return true;
}

// --- console ---------------------------------------------------------------------------------------------------------------------

void console_text(Vm& vm, const Value* args, uint32_t argc, uint32_t from, String* out) {
  for (uint32_t i = from; i < argc; ++i) {
    if (i > from) out->push_back(' ');
    vm.describe(args[i], out, 0);
  }
}

NATIVE(console_assert) {
  if (argc > 0 && Vm::to_boolean(args[0])) return true;
  String text(vm.allocator());
  text.append("Assertion failed");
  if (argc > 1) {
    text.append(": ");
    console_text(vm, args, argc, 1, &text);
  }
  if (vm.host()) vm.host()->console(3, text.view());
  return true;
}

NATIVE(console_log_like) {
  String text(vm.allocator());
  console_text(vm, args, argc, 0, &text);
  if (vm.host()) vm.host()->console(0, text.view());
  return true;
}

NATIVE(console_time) {
  String label(vm.allocator());
  arg_text(vm, argc ? args[0] : str_value(vm, "default"), &label);
  String key(vm.allocator());
  key.append("__time_");
  key.append(label.view());
  vm.define(vm.internals(), vm.intern(key.view()), num_value(vm.clock_ms()), 0);   // (the host's own: see Vm::internals())
  return true;
}

bool console_time_report(Vm& vm, const Value* args, uint32_t argc, bool end) {
  String label(vm.allocator());
  arg_text(vm, argc ? args[0] : str_value(vm, "default"), &label);
  String key(vm.allocator());
  key.append("__time_");
  key.append(label.view());
  Value start;
  if (!vm.get_plain(vm.internals(), vm.intern(key.view()), &start) || !start.is_number()) return true;
  String text(vm.allocator());
  text.append(label.view());
  text.append(": ");
  text.append_uint(static_cast<uint64_t>(vm.clock_ms() - start.u.number));
  text.append("ms");
  if (vm.host()) vm.host()->console(0, text.view());
  if (end) vm.delete_property(vm.internals(), vm.intern(key.view()));
  return true;
}
NATIVE(console_time_end) { return console_time_report(vm, args, argc, true); }
NATIVE(console_time_log) { return console_time_report(vm, args, argc, false); }

NATIVE(console_count) {
  String label(vm.allocator());
  arg_text(vm, argc ? args[0] : str_value(vm, "default"), &label);
  String key(vm.allocator());
  key.append("__count_");
  key.append(label.view());
  Value n;
  const double next = (vm.get_plain(vm.internals(), vm.intern(key.view()), &n) && n.is_number() ? n.u.number : 0) + 1;
  vm.define(vm.internals(), vm.intern(key.view()), num_value(next), 0);
  String text(vm.allocator());
  text.append(label.view());
  text.append(": ");
  text.append_uint(static_cast<uint64_t>(next));
  if (vm.host()) vm.host()->console(0, text.view());
  return true;
}

// --- Observers and other things that exist but report nothing ---------------------------------------------------------------------

NATIVE(observer_constructor) {
  if (self.is_object() && argc > 0) vm.define(self.as_object(), vm.key("__callback"), args[0], 0);
  *result = self;
  return true;
}

NATIVE(empty_array_native) {
  *result = Value::make_object(vm.new_array());
  return true;
}

// --- matchMedia ---------------------------------------------------------------------------------------------------------------------

NATIVE(win_match_media) {
  DomBindings::Impl& c = impl(vm);
  String query(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &query)) return false;
  JsObject* mql = vm.new_object(c.media_query_proto);
  const bool matches = media_matches(query.view(), c.host.media());
  vm.define_named(mql, "media", str_value(vm, media_valid(query.view()) ? query.view() : StringView("not all")));
  vm.define_named(mql, "matches", bool_value(matches));
  vm.define_named(mql, "onchange", Value::make_null());
  vm.define(mql, vm.key("__q"), str_value(vm, query.view()), 0);
  vm.array_push(c.media_lists, Value::make_object(mql));
  *result = Value::make_object(mql);
  return true;
}

NATIVE(mql_add_listener) {   // addListener(fn) / addEventListener("change", fn)
  if (!self.is_object()) return true;
  JsObject* mql = self.as_object();
  Value fn = argc > 1 && arg_at(args, argc, 0).is_string() ? args[1] : arg_at(args, argc, 0);
  if (argc > 1 && arg_at(args, argc, 0).is_string() && !args[0].as_string()->view().equals("change")) return true;
  if (!Vm::is_callable(fn) && !fn.is_object()) return true;
  JsString* key = vm.key("__fns");
  Value list;
  if (!vm.get_plain(mql, key, &list) || !list.is_object()) {
    list = Value::make_object(vm.new_array());
    vm.define(mql, key, list, 0);
  }
  for (uint32_t i = 0; i < list.as_object()->length; ++i)
    if (vm.strict_equals(list.as_object()->items[i], fn)) return true;
  vm.array_push(list.as_object(), fn);
  return true;
}

NATIVE(mql_remove_listener) {
  if (!self.is_object()) return true;
  Value fn = argc > 1 && arg_at(args, argc, 0).is_string() ? args[1] : arg_at(args, argc, 0);
  Value list;
  if (!vm.get_plain(self.as_object(), vm.key("__fns"), &list) || !list.is_object()) return true;
  JsObject* l = list.as_object();
  for (uint32_t i = 0; i < l->length; ++i) {
    if (vm.strict_equals(l->items[i], fn)) {
      for (uint32_t k = i + 1; k < l->length; ++k) l->items[k - 1] = l->items[k];
      --l->length;
      break;
    }
  }
  return true;
}

NATIVE(mql_dispatch) {
  *result = bool_value(true);
  return true;
}

bool window_set(Vm& vm, JsObject*, JsString* key, const Value& value, HostClass::Set* out) {
  (void)vm;
  (void)key;
  (void)value;
  *out = HostClass::Set::NotHandled;
  return true;
}

HostClass::Set window_set_property(Vm& vm, JsObject* o, JsString* key, const Value& value) {
  HostClass::Set r;
  window_set(vm, o, key, value, &r);
  if (key->view().equals("location")) {
    DomBindings::Impl& c = impl(vm);
    String text(vm.allocator()), url(vm.allocator());
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    resolve_url(vm, c, text.view(), &url);
    c.host.navigate(url.view(), false);
    return HostClass::Set::Handled;
  }
  return r;
}

const HostClass kWindowClass = {"Window", nullptr, window_set_property, nullptr, nullptr};

// Named access on the window (HTML: "named access on the Window object"): a name that nothing else on the window answers is the element with that id, or the
// embed / form / img / object / iframe with that name (an iframe gives its window). The object that answers sits in the window's prototype chain, behind
// Window.prototype (the standard's WindowProperties object), and only answers names that the objects behind it do not have.
bool named_window_get(Vm& vm, JsObject* object, JsString* key, Value* out) {
  if (key->symbol) return false;
  const StringView name = key->view();
  if (name.empty() || name.starts_with("__")) return false;   // (the engine's own hooks are looked up on the window all the time)
  if (object->proto && vm.has_property(object->proto, key)) return false;
  DomBindings::Impl& c = impl(vm);
  if (c.named_version != c.doc.version() || c.named_names.count() > 64) {
    c.named_version = c.doc.version();
    c.named_names.clear();
    c.named_nodes.clear();
  }
  dom::Node* found = nullptr;
  bool known = false;
  for (uint64_t i = 0; i < c.named_names.count() && !known; ++i)
    if (c.named_names[i].view().equals(name)) {
      found = c.named_nodes[i];
      known = true;
    }
  if (!known) {
    const dom::Node* root = c.doc.root();
    for (dom::Node* n = root ? root->first_child : nullptr; n && !found; n = dom::next_in_tree(n, root)) {
      if (!n->is_element()) continue;
      StringView value;
      if (dom::get_attribute(n, "id", &value) && value.equals(name)) found = n;
      else if ((n->is_tag("embed") || n->is_tag("form") || n->is_tag("img") || n->is_tag("object") || n->is_tag("iframe") || n->is_tag("frame")) && dom::get_attribute(n, "name", &value) && value.equals(name)) found = n;
    }
    String copy(vm.allocator());
    copy.assign(name);
    if (c.named_names.push_back(util::move(copy))) c.named_nodes.push_back(found);
  }
  if (!found) return false;
  *out = node_value(c, found);
  StringView frame_name;
  if ((found->is_tag("iframe") || found->is_tag("frame")) && dom::get_attribute(found, "name", &frame_name) && frame_name.equals(name)) {
    Value window;
    if (vm.get_named(*out, "contentWindow", &window) && window.is_object()) *out = window;
  }
  return true;
}

const HostClass kNamedWindowClass = {"WindowProperties", named_window_get, nullptr, nullptr, nullptr, true};

// __set_popover_open(element, open): the showing state of a popover (:popover-open; a closed popover is not displayed).
NATIVE(set_popover_open) {
  dom::Node* n = node_of(arg_at(args, argc, 0));
  if (!n || !n->is_element()) return true;
  const bool open = Vm::to_boolean(arg_at(args, argc, 1));
  if (open == ((n->ui_state & dom::kUiPopoverOpen) != 0)) return true;
  if (open) n->ui_state |= dom::kUiPopoverOpen;
  else n->ui_state &= static_cast<uint8_t>(~dom::kUiPopoverOpen);
  n->owner->touch_at(n, true);
  return true;
}

// __shadow_of(element): its shadow root, open or closed (for the built-in script: custom element reactions reach into closed trees too).
NATIVE(shadow_of) {
  dom::Node* n = node_of(arg_at(args, argc, 0));
  *result = n && n->is_element() && n->shadow ? node_value(impl(vm), n->shadow) : Value::make_null();
  return true;
}

// __set_html_unsafe(element or shadow root, html): as innerHTML, but declarative shadow roots in the markup are attached.
NATIVE(set_html_unsafe) {
  dom::Node* n = node_of(arg_at(args, argc, 0));
  String html(vm.allocator());
  if (!n || !arg_string(vm, arg_at(args, argc, 1), &html)) return n ? false : vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  const dom::DomError e = dom::set_inner_html(n, html.view(), true);
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

// __install_named_window(): puts the named properties object into the window's prototype chain, in front of EventTarget.prototype (once the chain is final).
NATIVE(install_named_window) {
  JsObject* g = vm.global();
  Value target_proto;
  if (!vm.get_named(Value::make_object(g), "__event_target_proto", &target_proto) || !target_proto.is_object()) return true;
  for (JsObject* o = g; o && o->proto; o = o->proto) {
    if (o->proto->host == &kNamedWindowClass) return true;   // (already there)
    if (o->proto != target_proto.as_object()) continue;
    JsObject* named = vm.new_host_object(target_proto.as_object(), &kNamedWindowClass, nullptr);
    if (named) o->proto = named;
    return true;
  }
  return true;
}

void define_function_global(Vm& vm, const char* name, NativeFn fn, uint32_t arity) { vm.define_native(vm.global(), name, fn, arity); }

// --- Fullscreen: the script side (WebPrelude.cpp) keeps the promises and events; these ask the page and the window.
NATIVE(fs_supported) {
  (void)self; (void)args; (void)argc;
  *result = bool_value(impl(vm).host.fullscreen_supported());
  return true;
}
// __fs_request(element): true if the window went fullscreen with that element.
// __is_element(v): whether `v` is an element of a document (its wrapper, not an object made to look like one): the brand check of Element's operations
// written in script.
NATIVE(is_element) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  *result = bool_value(n && n->is_element());
  return true;
}
NATIVE(fs_request) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  *result = bool_value(n && impl(vm).host.fullscreen_request(n));
  return true;
}
// __host_get(object, name): what the host answers for an attribute of the object (the accessors on the interfaces' prototypes read through this, so that a script
// that takes `Object.getOwnPropertyDescriptor(Node.prototype, 'childNodes').get` and calls it on a node gets the node's child list); undefined if it has none.
NATIVE(host_get) {
  (void)self;
  const Value target = arg_at(args, argc, 0);
  String name(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 1), &name)) return false;
  *result = Value();
  if (!target.is_object()) return true;
  JsObject* o = target.as_object();
  if (!o->host || !o->host->get) return true;
  Value found;
  if ((o->host == &kNodeHostClass ? node_interface_get : o->host->get)(vm, o, vm.intern(name.view()), &found)) *result = found;
  return true;
}
// __host_set(object, name, value): what an assignment to the attribute does to the object, if the host handles it (the setters on the interfaces' prototypes call this, so
// that a script that takes `Object.getOwnPropertyDescriptor(Node.prototype, 'textContent').set` and calls it on a node changes the node, as ShadyDOM does). False if the host
// does not know the attribute (the setter then makes an own property, as an assignment to any other object does).
NATIVE(host_set) {
  (void)self;
  const Value target = arg_at(args, argc, 0);
  String name(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 1), &name)) return false;
  *result = bool_value(false);
  if (!target.is_object()) return true;
  JsObject* o = target.as_object();
  if (!o->host || !o->host->set) return true;
  switch ((o->host == &kNodeHostClass ? node_interface_set : o->host->set)(vm, o, vm.intern(name.view()), arg_at(args, argc, 2))) {
    case HostClass::Set::Handled: *result = bool_value(true); return true;
    case HostClass::Set::Threw: return false;
    case HostClass::Set::NotHandled: return true;
  }
  return true;
}
// __make_node(document, kind, nameOrTarget, data): kind 7 a processing instruction, 4 a CDATA section.
NATIVE(make_node) {
  (void)self;
  dom::Node* d = node_of(arg_at(args, argc, 0));
  double kind = 0;
  String name(vm.allocator()), data(vm.allocator()), system(vm.allocator());
  if (!vm.to_number(arg_at(args, argc, 1), &kind) || !arg_text(vm, arg_at(args, argc, 2), &name) || !arg_text(vm, arg_at(args, argc, 3), &data) || !arg_text(vm, arg_at(args, argc, 4), &system)) return false;
  *result = Value::make_null();
  if (!d) return true;
  if (kind == 10) {   // a doctype: name, public identifier (data), system identifier
    dom::Node* t = d->owner->create_doctype(name.view(), data.view(), system.view());
    if (!t) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
    *result = node_value(impl(vm), t);
    return true;
  }
  dom::Node* n = kind == 7 ? d->owner->create_comment(data.view()) : d->owner->create_text(data.view());
  if (!n) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  n->dom_type = kind == 7 ? 7 : 4;
  n->name.assign(kind == 7 ? name.view() : StringView("#cdata-section"));
  *result = node_value(impl(vm), n);
  return true;
}

// __set_attr_ns(element, namespace, qualifiedName, value): an attribute with a namespace. __attr_ns(element, qualifiedName): its namespace (null if it has none, undefined if
// there is no such attribute). __attr_names(element): the qualified names, in order.
NATIVE(set_attr_ns) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  String ns(vm.allocator()), name(vm.allocator()), value(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 1), &ns) || !arg_text(vm, arg_at(args, argc, 2), &name) || !arg_text(vm, arg_at(args, argc, 3), &value)) return false;
  *result = Value();
  if (!n || !n->is_element()) return true;
  const dom::DomError e = dom::set_attribute(n, name.view(), value.view());
  if (e != dom::DomError::None) [[unlikely]] return throw_dom_error(vm, e);
  for (uint64_t i = 0; i < n->attrs.count(); ++i) {
    String lowered(vm.allocator());
    for (char c : name.view()) lowered.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c);
    if (n->attrs[i].name.view().equals(lowered.view())) n->attrs[i].ns.assign(ns.view());
  }
  return true;
}

NATIVE(attr_ns) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  String name(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 1), &name)) return false;
  *result = Value();
  if (!n || !n->is_element()) return true;
  for (uint64_t i = 0; i < n->attrs.count(); ++i) {
    String lowered(vm.allocator());
    for (char c : name.view()) lowered.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c);
    if (n->attrs[i].name.view().equals(lowered.view())) {
      *result = n->attrs[i].ns.empty() ? Value::make_null() : str_value(vm, n->attrs[i].ns.view());
      return true;
    }
  }
  return true;
}

// __detach_buffer(arrayBuffer): the buffer is transferred away (structuredClone with `transfer`): it has no bytes any more.
NATIVE(detach_buffer) {
  (void)self;
  (void)result;
  const Value b = arg_at(args, argc, 0);
  if (b.is_object()) script::detach_array_buffer(b.as_object());   // (does nothing for an object that is no ArrayBuffer)
  return true;
}

// __set_content_type(document, type): the document is XML of that type (DOMParser, createDocument).
NATIVE(set_content_type) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  String type(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 1), &type)) return false;
  if (n && n->type == dom::NodeType::Document) n->owner->content_type.assign(type.view());
  *result = Value();
  return true;
}

// __cookie_details(url): the cookies a script can see, as text (see IDomHost::cookie_details). __cookie_write(setCookie): true if the cookie was kept.
NATIVE(cookie_details) {
  (void)self;
  String url(vm.allocator()), out(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &url)) return false;
  impl(vm).host.cookie_details(url.view(), &out);
  *result = str_value(vm, out.view());
  return true;
}
NATIVE(cookie_write) {
  (void)self;
  String text(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  *result = bool_value(impl(vm).host.cookie_write(text.view()));
  return true;
}

NATIVE(clipboard_get) {
  (void)self; (void)args; (void)argc;
  String text(vm.allocator());
  *result = impl(vm).host.clipboard_read(&text) ? str_value(vm, text.view()) : Value::make_null();
  return true;
}

// __clipboard_formats(): the MIME types on the clipboard, comma separated ("" when it is empty).
NATIVE(clipboard_formats) {
  (void)self; (void)args; (void)argc;
  String csv(vm.allocator());
  impl(vm).host.clipboard_formats(&csv);
  *result = str_value(vm, csv.view());
  return true;
}

// __clipboard_read(format): the bytes of that format as a string, or null.
NATIVE(clipboard_read_format) {
  (void)self;
  String format(vm.allocator()), bytes(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &format)) return false;
  *result = impl(vm).host.clipboard_read_format(format.view(), &bytes) ? str_value(vm, bytes.view()) : Value::make_null();
  return true;
}

// __clipboard_write(text, html, png): each a string or null; false if the browser could not.
NATIVE(clipboard_write_items) {
  (void)self;
  String text(vm.allocator()), html(vm.allocator()), image(vm.allocator());
  ClipboardData data;
  const Value t = arg_at(args, argc, 0), h = arg_at(args, argc, 1), i = arg_at(args, argc, 2);
  if (!t.is_nullish()) {
    if (!arg_text(vm, t, &text)) return false;
    data.has_text = true;
  }
  if (!h.is_nullish()) {
    if (!arg_text(vm, h, &html)) return false;
    data.has_html = true;
  }
  if (!i.is_nullish()) {
    if (!arg_text(vm, i, &image)) return false;
    data.has_image = true;
  }
  data.text = text.view();
  data.html = html.view();
  data.image_png = image.view();
  *result = bool_value(impl(vm).host.clipboard_write_items(data));
  return true;
}

NATIVE(clipboard_set) {
  (void)self;
  String text(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  impl(vm).host.clipboard_write(text.view());
  *result = Value();
  return true;
}

NATIVE(pip_supported) {
  (void)self; (void)args; (void)argc;
  *result = bool_value(impl(vm).host.pip_supported());
  return true;
}
// __pip_request(video): [code, width, height]; the code is 0 when the video is in the window now.
NATIVE(pip_request) {
  (void)self;
  uint32_t w = 0, h = 0;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  const int code = impl(vm).host.pip_request(n, &w, &h);
  JsObject* out = vm.new_array();
  if (!out) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
  vm.array_push(out, num_value(code));
  vm.array_push(out, num_value(w));
  vm.array_push(out, num_value(h));
  *result = Value::make_object(out);
  return true;
}
NATIVE(pip_exit) {
  (void)self; (void)args; (void)argc;
  impl(vm).host.pip_exit();
  *result = Value();
  return true;
}
NATIVE(pip_element) {
  (void)self; (void)args; (void)argc;
  *result = node_value(impl(vm), impl(vm).host.pip_element());
  return true;
}

NATIVE(fs_exit) {
  (void)self; (void)args; (void)argc;
  impl(vm).host.fullscreen_exit();
  *result = Value();
  return true;
}
NATIVE(fs_element) {
  (void)self; (void)args; (void)argc;
  *result = node_value(impl(vm), impl(vm).host.fullscreen_element());
  return true;
}

}  // namespace

// Scrolls the page. NaN and the infinities count as 0. It goes no further to the side than there is something; how far down it goes is for the window to say.
void scroll_window(DomBindings::Impl& c, double x, double y) {
  const auto whole = [](double v) { return v - v != 0 ? 0 : v > 100000000 ? 100000000 : v < -100000000 ? -100000000 : static_cast<int32_t>(v < 0 ? v - 0.5 : v + 0.5); };
  int32_t to_x = whole(x), width = 0, height = 0, left = 0;
  if (to_x != 0) {
    const int32_t most = c.host.page_extent(&width, &height, &left) && width > c.host.media().width ? width - c.host.media().width : 0;
    to_x = to_x > most ? most : to_x < left ? left : to_x;
  }
  c.scroll_x = to_x;
  c.scroll_y = y > 0 ? whole(y) : 0;
  c.host.scroll_to(c.scroll_x, c.scroll_y);
  update_metrics(c);
}

void update_metrics(DomBindings::Impl& c) {
  Vm& vm = c.vm;
  JsObject* g = vm.global();
  const MediaEnvironment& env = c.host.media();
  vm.define_named(g, "innerWidth", num_value(env.width));
  vm.define_named(g, "innerHeight", num_value(env.height));
  vm.define_named(g, "outerWidth", num_value(env.width));
  vm.define_named(g, "outerHeight", num_value(env.height));
  vm.define_named(g, "scrollX", num_value(c.scroll_x));
  vm.define_named(g, "pageXOffset", num_value(c.scroll_x));
  vm.define_named(g, "scrollY", num_value(c.scroll_y));
  vm.define_named(g, "pageYOffset", num_value(c.scroll_y));
  vm.define_named(g, "devicePixelRatio", num_value(env.resolution_dpi / 96.0));
  Value screen;
  if (vm.get_named(Value::make_object(g), "screen", &screen) && screen.is_object()) {
    const int sw = env.screen_width > 0 ? env.screen_width : env.width, sh = env.screen_height > 0 ? env.screen_height : env.height;
    // (once the page library is up the screen's values are in a record its getters read - WebPrelude.cpp: lift)
    JsObject* target = values_of(vm, screen.as_object());
    vm.define_named(target, "width", num_value(sw));
    vm.define_named(target, "height", num_value(sh));
    vm.define_named(target, "availWidth", num_value(sw));
    vm.define_named(target, "availHeight", num_value(sh));
  }
}

uint32_t media_changed_impl(DomBindings::Impl& c) {
  Vm& vm = c.vm;
  uint32_t changed = 0;
  vm.hold_collector();
  for (uint32_t i = 0; i < c.media_lists->length; ++i) {
    JsObject* mql = c.media_lists->items[i].as_object();
    Value q, was;
    if (!vm.get_plain(mql, vm.key("__q"), &q) || !q.is_string() || !vm.get_plain(mql, vm.intern("matches"), &was)) continue;
    const bool now = media_matches(q.as_string()->view(), c.host.media());
    if (now == Vm::to_boolean(was)) continue;
    ++changed;
    vm.define_named(mql, "matches", bool_value(now));
    // the change event: { type: "change", matches, media }
    JsObject* e = vm.new_plain();
    vm.define_named(e, "type", str_value(vm, "change"));
    vm.define_named(e, "matches", bool_value(now));
    Value media;
    vm.get_plain(mql, vm.intern("media"), &media);
    vm.define_named(e, "media", media);
    vm.define_named(e, "target", Value::make_object(mql));
    vm.define_named(e, "currentTarget", Value::make_object(mql));
    const Value event = Value::make_object(e);
    Value handler;
    if (vm.get_plain(mql, vm.intern("onchange"), &handler) && Vm::is_callable(handler)) {
      Value ignored;
      if (!vm.call(handler, Value::make_object(mql), &event, 1, &ignored)) {
        String text(vm.allocator());
        vm.take_exception(&text);
        if (!fire_error_event(c, text.view()) && c.error_count++ == 0) c.first_error.assign(text.view());
      }
    }
    Value list;
    if (vm.get_plain(mql, vm.key("__fns"), &list) && list.is_object()) {
      List<Value> copy(vm.allocator());
      for (uint32_t k = 0; k < list.as_object()->length; ++k) copy.push_back(list.as_object()->items[k]);
      for (uint64_t k = 0; k < copy.count(); ++k) {
        Value fn = copy[k], self = Value::make_object(mql);
        if (!Vm::is_callable(fn)) {
          Value handle;
          if (!vm.get_named(fn, "handleEvent", &handle) || !Vm::is_callable(handle)) continue;
          self = fn;
          fn = handle;
        }
        Value ignored;
        if (!vm.call(fn, self, &event, 1, &ignored)) {
          String text(vm.allocator());
          vm.take_exception(&text);
          if (!fire_error_event(c, text.view()) && c.error_count++ == 0) c.first_error.assign(text.view());
        }
      }
    }
  }
  vm.release_collector();
  return changed;
}

bool install_window(DomBindings::Impl& c) {
  Vm& vm = c.vm;
  JsObject* g = vm.global();
  g->host = &kWindowClass;
  vm.define_named(g, "__time_origin", num_value(vm.clock_ms()), 0);
  vm.define_native(g, "__install_named_window", install_named_window, 0);
  vm.define_native(g, "__set_popover_open", set_popover_open, 2);
  vm.define_native(g, "__shadow_of", shadow_of, 1);
  vm.define_native(g, "__set_html_unsafe", set_html_unsafe, 2);
  vm.define_native(g, "__set_content_type", set_content_type, 2);
  vm.define_native(g, "__detach_buffer", detach_buffer, 1);
  vm.define_native(g, "__set_attr_ns", set_attr_ns, 4);
  vm.define_native(g, "__make_node", make_node, 5);
  vm.define_native(g, "__attr_ns", attr_ns, 2);
  vm.define_native(g, "__cookie_details", cookie_details, 1);
  vm.define_native(g, "__cookie_write", cookie_write, 1);
  vm.define_native(g, "__clipboard_get", clipboard_get, 0);
  vm.define_native(g, "__clipboard_set", clipboard_set, 1);
  vm.define_native(g, "__clipboard_formats", clipboard_formats, 0);
  vm.define_native(g, "__clipboard_read", clipboard_read_format, 1);
  vm.define_native(g, "__clipboard_write", clipboard_write_items, 3);
  vm.define_native(g, "__pip_supported", pip_supported, 0);
  vm.define_native(g, "__pip_request", pip_request, 1);
  vm.define_native(g, "__pip_exit", pip_exit, 0);
  vm.define_native(g, "__pip_element", pip_element, 0);
  vm.define_native(g, "__set_hidden", set_hidden, 1);
  vm.define_native(g, "__rect", node_page_rect, 1);
  vm.define_native(g, "__bounds", node_page_bounds, 1);
  vm.define_native(g, "__clips", node_clips_native, 1);
  vm.define_native(g, "__classic_script_source", classic_script_source, 1);
  vm.define_native(g, "__worker_import_source", worker_import_source, 1);
  vm.define_native(g, "__run_classic_script", run_classic_script, 3);
  vm.define_native(g, "__error_site", error_site, 1);
  vm.define_native(g, "__layout_ready", layout_ready_native, 0);
  vm.define_native(g, "__font_set", font_set, 4);
  vm.define_native(g, "__font_remove", font_remove, 1);
  vm.define_native(g, "__font_state", font_state, 1);
  vm.define_native(g, "__font_store", font_store, 2);
  vm.define_native(g, "__history_entries", history_entries, 0);
  vm.define_native(g, "__nav_state", nav_state, 1);
  vm.define_native(g, "__nav_go_key", nav_go_key, 1);
  vm.define_native(g, "__open_window", open_window, 3);
  vm.define_native(g, "__close_window", close_window, 0);
  vm.define_native(g, "__fs_supported", fs_supported, 0);
  vm.define_native(g, "__fs_request", fs_request, 1);
  vm.define_native(g, "__is_element", is_element, 1);
  vm.define_native(g, "__fs_exit", fs_exit, 0);
  vm.define_native(g, "__host_get", host_get, 2);
  vm.define_native(g, "__host_set", host_set, 3);
  vm.define_native(g, "__fs_element", fs_element, 0);

  // location and history
  c.location_proto = nullptr;
  c.location_proto = vm.new_plain();
  vm.define_native(c.location_proto, "assign", location_assign, 1);
  vm.define_native(c.location_proto, "replace", location_replace, 1);
  vm.define_native(c.location_proto, "reload", location_reload, 0);
  vm.define_native(c.location_proto, "toString", location_to_string, 0);
  c.location = vm.new_host_object(c.location_proto, &kLocationClass, &c);
  vm.define_named(g, "location", Value::make_object(c.location), kWritable);
  c.history_proto = vm.new_plain();
  vm.define_native(c.history_proto, "back", history_back, 0);
  vm.define_native(c.history_proto, "forward", history_forward, 0);
  vm.define_native(c.history_proto, "go", history_go, 1);
  vm.define_native(c.history_proto, "pushState", history_push_state, 3);
  vm.define_native(c.history_proto, "replaceState", history_replace_state, 3);
  JsObject* history = vm.new_host_object(c.history_proto, &kHistoryClass, &c);
  vm.define_named(history, "scrollRestoration", str_value(vm, "auto"), kWritable);
  vm.define_named(g, "history", Value::make_object(history), kWritable);

  // storage
  c.storage_proto = vm.new_plain();
  vm.define_native(c.storage_proto, "getItem", storage_get_item, 1);
  vm.define_native(c.storage_proto, "setItem", storage_set_item, 2);
  vm.define_native(c.storage_proto, "removeItem", storage_remove_item, 1);
  vm.define_native(c.storage_proto, "clear", storage_clear, 0);
  vm.define_native(c.storage_proto, "key", storage_key, 1);
  {
    JsObject* storage_ctor = vm.new_native([](Vm& v, const Value&, const Value*, uint32_t, Value*) { return v.throw_error(ErrorKind::TypeError, "Illegal constructor"); }, "Storage", 0);
    vm.define(storage_ctor, vm.prototype_name(), Value::make_object(c.storage_proto), kNonConfigurable);
    vm.define(c.storage_proto, vm.intern("constructor"), Value::make_object(storage_ctor), kWritable);
    vm.define_named(g, "Storage", Value::make_object(storage_ctor), kWritable);
  }
  c.local_storage = vm.new_host_object(c.storage_proto, &kStorageClass, &c.host.local_storage());
  c.session_storage = vm.new_host_object(c.storage_proto, &kStorageClass, &c.host.session_storage());
  vm.define_named(g, "localStorage", Value::make_object(c.local_storage), kWritable);
  vm.define_named(g, "sessionStorage", Value::make_object(c.session_storage), kWritable);

  // media queries
  c.media_query_proto = vm.new_plain();
  vm.define_native(c.media_query_proto, "addListener", mql_add_listener, 1);
  vm.define_native(c.media_query_proto, "removeListener", mql_remove_listener, 1);
  vm.define_native(c.media_query_proto, "addEventListener", mql_add_listener, 2);
  vm.define_native(c.media_query_proto, "removeEventListener", mql_remove_listener, 2);
  vm.define_native(c.media_query_proto, "dispatchEvent", mql_dispatch, 1);
  define_function_global(vm, "matchMedia", win_match_media, 1);

  // functions of the window
  define_function_global(vm, "getComputedStyle", win_get_computed_style, 2);
  define_function_global(vm, "requestAnimationFrame", win_request_animation_frame, 1);
  define_function_global(vm, "cancelAnimationFrame", win_cancel_animation_frame, 1);
  define_function_global(vm, "queueMicrotask", win_queue_microtask, 1);
  define_function_global(vm, "scrollTo", win_scroll_to, 2);
  define_function_global(vm, "scroll", win_scroll_to, 2);
  define_function_global(vm, "scrollBy", win_scroll_by, 2);
  define_function_global(vm, "confirm", win_confirm, 1);
  define_function_global(vm, "prompt", win_prompt, 2);
  for (const char* name : {"focus", "blur", "print", "stop", "moveTo", "resizeTo"}) define_function_global(vm, name, win_do_nothing, 0);
  define_function_global(vm, "structuredClone", win_structured_clone, 1);
  define_function_global(vm, "btoa", win_btoa, 1);
  define_function_global(vm, "atob", win_atob, 1);
  define_function_global(vm, "encodeURIComponent", win_encode_uri_component, 1);
  define_function_global(vm, "encodeURI", win_encode_uri, 1);
  define_function_global(vm, "decodeURIComponent", win_decode_uri_component, 1);
  define_function_global(vm, "decodeURI", win_decode_uri, 1);
  vm.define_named(g, "name", str_value(vm, ""), kWritable);
  vm.define_named(g, "status", str_value(vm, ""), kWritable);
  vm.define_named(g, "closed", bool_value(false), kWritable);
  vm.define_named(g, "length", num_value(0), kWritable);
  vm.define_named(g, "opener", Value::make_null(), kWritable);
  vm.define_named(g, "top", Value::make_object(g), kWritable);
  vm.define_named(g, "parent", Value::make_object(g), kWritable);
  vm.define_named(g, "frames", Value::make_object(g), kWritable);
  vm.define_named(g, "frameElement", Value::make_null(), kWritable);
  vm.define_named(g, "isSecureContext", bool_value(false), kWritable);
  vm.define_named(g, "onload", Value::make_null(), kWritable);

  // screen, navigator, performance
  JsObject* screen = vm.new_plain();
  vm.define_named(screen, "colorDepth", num_value(24));
  vm.define_named(screen, "pixelDepth", num_value(24));
  JsObject* orientation = vm.new_plain();
  vm.define_named(orientation, "type", str_value(vm, "landscape-primary"));
  vm.define_named(orientation, "angle", num_value(0));
  vm.define_named(screen, "orientation", Value::make_object(orientation));
  vm.define_named(g, "screen", Value::make_object(screen), kWritable);
  Value navigator;
  if (vm.get_named(Value::make_object(g), "navigator", &navigator) && navigator.is_object()) {
    JsObject* n = navigator.as_object();
    vm.define_named(n, "platform", str_value(vm, "TheoryCraftOS"));
    vm.define_named(n, "vendor", str_value(vm, ""));
    vm.define_named(n, "onLine", bool_value(true));
    vm.define_named(n, "cookieEnabled", bool_value(true));
    vm.define_named(n, "hardwareConcurrency", num_value(1));
    vm.define_named(n, "doNotTrack", Value::make_null());
    JsObject* languages = vm.new_array();
    vm.array_push(languages, str_value(vm, "en-US"));
    vm.define_named(n, "languages", Value::make_object(languages));
  }
  JsObject* performance = vm.new_plain();
  vm.define_native(performance, "now", performance_now, 0);
  vm.define_native(performance, "mark", win_do_nothing, 1);
  vm.define_native(performance, "measure", win_do_nothing, 1);
  vm.define_native(performance, "getEntriesByName", empty_array_native, 1);
  vm.define_native(performance, "getEntriesByType", empty_array_native, 1);
  vm.define_named(performance, "timeOrigin", num_value(vm.clock_ms()));
  {   // performance.timing (the old Navigation Timing API that pages still read): every moment is when the page started
    JsObject* timing = vm.new_plain();
    for (const char* name : {"navigationStart", "unloadEventStart", "unloadEventEnd", "redirectStart", "redirectEnd", "fetchStart", "domainLookupStart", "domainLookupEnd",
                             "connectStart", "connectEnd", "secureConnectionStart", "requestStart", "responseStart", "responseEnd", "domLoading", "domInteractive",
                             "domContentLoadedEventStart", "domContentLoadedEventEnd", "domComplete", "loadEventStart", "loadEventEnd"})
      vm.define_named(timing, name, num_value(vm.clock_ms()));
    vm.define_named(performance, "timing", Value::make_object(timing));
    JsObject* navigation = vm.new_plain();
    vm.define_named(navigation, "type", num_value(0));
    vm.define_named(navigation, "redirectCount", num_value(0));
    vm.define_named(performance, "navigation", Value::make_object(navigation));
  }
  vm.define_named(g, "performance", Value::make_object(performance), kWritable);

  // console extras
  Value console;
  if (vm.get_named(Value::make_object(g), "console", &console) && console.is_object()) {
    JsObject* o = console.as_object();
    vm.define_native(o, "assert", console_assert, 2);
    vm.define_native(o, "dir", console_log_like, 1);
    vm.define_native(o, "table", console_log_like, 1);
    vm.define_native(o, "group", console_log_like, 1);
    vm.define_native(o, "groupCollapsed", console_log_like, 1);
    vm.define_native(o, "groupEnd", win_do_nothing, 0);
    vm.define_native(o, "trace", console_log_like, 1);
    vm.define_native(o, "clear", win_do_nothing, 0);
    vm.define_native(o, "time", console_time, 1);
    vm.define_native(o, "timeEnd", console_time_end, 1);
    vm.define_native(o, "timeLog", console_time_log, 1);
    vm.define_native(o, "count", console_count, 1);
  }

  // observers and the like exist but never report
  for (const char* name : {"MutationObserver", "PerformanceObserver"}) {
    JsObject* proto = vm.new_plain();
    vm.define_native(proto, "observe", win_do_nothing, 1);
    vm.define_native(proto, "unobserve", win_do_nothing, 1);
    vm.define_native(proto, "disconnect", win_do_nothing, 0);
    vm.define_native(proto, "takeRecords", empty_array_native, 0);
    JsObject* f = vm.new_native(observer_constructor, name, 1);
    vm.define(f, vm.prototype_name(), Value::make_object(proto), kNonConfigurable);
    vm.define(proto, vm.intern("constructor"), Value::make_object(f), kWritable);
    vm.define_named(g, name, Value::make_object(f), kWritable);
  }
  update_metrics(c);
  return !vm.halted();
}

}  // namespace bind

void DomBindings::set_ready_state(StringView state) {
  Impl& c = *impl_;
  vm_.define_named(bind::values_of(vm_, wrap(c.doc.root())), "readyState", bind::str_value(vm_, state), script::kWritable);
}

void DomBindings::set_hidden(bool hidden) { impl_->page_hidden = hidden; }

uint32_t DomBindings::pointer_capture() const { return impl_->pointer_capture; }
void DomBindings::clear_pointer_capture() { impl_->pointer_capture = 0; }
void DomBindings::set_pointer_buttons(int buttons) { impl_->pointer_buttons = buttons; }

void DomBindings::set_scroll(int32_t x, int32_t y) {
  impl_->scroll_x = x;
  impl_->scroll_y = y < 0 ? 0 : y;
  bind::update_metrics(*impl_);
}

int32_t DomBindings::scroll_x() const { return impl_->scroll_x; }
int32_t DomBindings::scroll_y() const { return impl_->scroll_y; }

void DomBindings::update_window_metrics() { bind::update_metrics(*impl_); }

uint32_t DomBindings::media_changed() { return bind::media_changed_impl(*impl_); }

}  // namespace browser
