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

// Events: the Event objects and their constructors, addEventListener and friends, dispatching with a capture phase, a target phase and a bubble phase,
// on* handlers (properties and attributes), and what a click does when no listener stopped it.
#include <initializer_list>
#include "Dom/Form.hpp"
#include "Browser/DomBindingsInternal.hpp"
#include "Browser/Url.hpp"
#include "Utility/Move.hpp"

namespace browser {
namespace bind {

void fire_error_event(DomBindings::Impl& c, StringView text) {
  if (c.in_error_event) {   // (an error of a listener of the error event is not told to the scope again; a worker's goes on to its Worker object)
    if (c.host.worker_scope()) c.host.worker_scope_fail(text, false, StringView());
    return;
  }
  Vm& vm = c.vm;
  Value hook;
  if (!vm.get_named(Value::make_object(vm.global()), "__window_error", &hook) || !Vm::is_callable(hook)) return;
  c.in_error_event = true;
  // (the hook is given the text and what was thrown, which the engine keeps alive until the call has it)
  const Value hook_args[2] = {Value::make_string(vm.new_string(text)), vm.taken_exception()};
  Value ignored;
  const bool called = vm.call(hook, Value(), hook_args, 2, &ignored);
  if (!called) {
    String dropped(vm.allocator());
    vm.take_exception(&dropped);
  }
  vm.forget_taken_exception();
  c.in_error_event = false;
}

namespace {

#define NATIVE(name) bool name(Vm& vm, const Value& self, const Value* args, uint32_t argc, Value* result)

JsString* hidden(Vm& vm, const char* name) { return vm.intern(name); }

// The listeners of an object: { type: [[function, capture, once], ...] }, kept in a property of its own that scripts do not see.
JsObject* listeners_of(Vm& vm, JsObject* target, bool create) {
  Value v;
  JsString* key = hidden(vm, "__l");
  if (vm.get_plain(target, key, &v) && v.is_object()) return v.as_object();
  if (!create) return nullptr;
  JsObject* l = vm.new_plain();
  vm.define(target, key, Value::make_object(l), 0);
  return l;
}

bool read_options(Vm& vm, const Value& options, bool* capture, bool* once, bool* passive = nullptr, bool* passive_given = nullptr) {
  *capture = *once = false;
  if (passive) *passive = false;
  if (passive_given) *passive_given = false;
  if (options.is_object()) {
    Value v;
    if (!vm.get_named(options, "capture", &v)) return false;
    *capture = Vm::to_boolean(v);
    if (!vm.get_named(options, "once", &v)) return false;
    *once = Vm::to_boolean(v);
    if (passive) {
      if (!vm.get_named(options, "passive", &v)) return false;
      *passive = Vm::to_boolean(v);
      if (passive_given) *passive_given = !v.is_undefined();
    }
  } else {
    *capture = Vm::to_boolean(options);
  }
  return true;
}

JsObject* event_target_object(Vm& vm, const Value& self) {
  if (self.is_object()) return self.as_object();
  if (self.is_nullish()) return vm.global();   // (addEventListener(...) called on its own)
  vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  return nullptr;
}

NATIVE(add_event_listener) {
  JsObject* target = event_target_object(vm, self);
  String type(vm.allocator());
  if (!target || !arg_text(vm, arg_at(args, argc, 0), &type)) return false;
  const Value fn = arg_at(args, argc, 1);
  bool capture, once, passive, passive_given;
  if (!read_options(vm, arg_at(args, argc, 2), &capture, &once, &passive, &passive_given)) return false;   // (read even for a null listener: pages detect the options this way)
  if (!Vm::is_callable(fn) && !fn.is_object()) return true;   // (null: nothing to add)
  if (!passive_given && (type.view().equals("touchstart") || type.view().equals("touchmove") || type.view().equals("wheel") || type.view().equals("mousewheel"))) {
    // (the scrolling events are passive by default on the window, the document, its element and the body: a listener there must not hold up scrolling)
    DomBindings::Impl& c = impl(vm);
    const dom::Node* node = node_of(self);
    passive = target == vm.global() || (node && (node->type == dom::NodeType::Document || node == c.doc.document_element() || node == c.doc.body()));
  }
  if (type.view().equals("wheel") || type.view().equals("mousewheel")) {
    DomBindings::Impl& c = impl(vm);
    (passive ? c.wheel_told : c.wheel_asked) = true;
    c.wheel_old_name |= type.view().equals("mousewheel");
  }
  JsObject* l = listeners_of(vm, target, true);
  JsString* key = vm.intern(type.view());
  Value list_value;
  JsObject* list;
  if (vm.get_plain(l, key, &list_value) && list_value.is_object()) {
    list = list_value.as_object();
  } else {
    list = vm.new_array();
    vm.define(l, key, Value::make_object(list), kWritable);
  }
  for (uint32_t i = 0; i < list->length; ++i) {   // (the same function for the same phase is added once)
    JsObject* e = list->items[i].as_object();
    if (vm.strict_equals(e->items[0], fn) && Vm::to_boolean(e->items[1]) == capture) return true;
  }
  JsObject* entry = vm.new_array(4);
  vm.array_push(entry, fn);
  vm.array_push(entry, bool_value(capture));
  vm.array_push(entry, bool_value(once));
  vm.array_push(entry, bool_value(passive));
  vm.array_push(list, Value::make_object(entry));
  return true;
}

NATIVE(remove_event_listener) {
  JsObject* target = event_target_object(vm, self);
  String type(vm.allocator());
  if (!target || !arg_text(vm, arg_at(args, argc, 0), &type)) return false;
  bool capture, once;
  if (!read_options(vm, arg_at(args, argc, 2), &capture, &once)) return false;
  JsObject* l = listeners_of(vm, target, false);
  Value list_value;
  if (!l || !vm.get_plain(l, vm.intern(type.view()), &list_value) || !list_value.is_object()) return true;
  JsObject* list = list_value.as_object();
  for (uint32_t i = 0; i < list->length; ++i) {
    JsObject* e = list->items[i].as_object();
    if (vm.strict_equals(e->items[0], arg_at(args, argc, 1)) && Vm::to_boolean(e->items[1]) == capture) {
      for (uint32_t k = i + 1; k < list->length; ++k) list->items[k - 1] = list->items[k];
      --list->length;
      break;
    }
  }
  return true;
}

bool event_flag(Vm& vm, JsObject* e, const char* name);

NATIVE(dispatch_event_native) {
  DomBindings::Impl& c = impl(vm);
  const Value event = arg_at(args, argc, 0);
  bool is_event = false;
  for (JsObject* p = event.is_object() ? event.as_object()->proto : nullptr; p && !is_event; p = p->proto) is_event = p == c.event_proto;
  if (!is_event) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
  dom::Node* node = node_of(self);
  const bool window = !node && (self.is_nullish() || (self.is_object() && self.as_object() == vm.global()));
  if (!node && !window && !self.is_object()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  if (event_flag(vm, event.as_object(), "__dispatching") || event_flag(vm, event.as_object(), "__uninit")) [[unlikely]]
    return throw_dom(vm, "InvalidStateError", "Failed to execute 'dispatchEvent' on 'EventTarget': The event is already being dispatched, or was not initialized.");
  vm.define_named(event.as_object(), "isTrusted", bool_value(false));
  bool prevented = false;
  // (the event is an argument, on the VM stack; what the dispatch keeps across the listeners hangs off it: __path, __keep. So the collector may run in the
  // listeners - YouTube builds its whole results page in one)
  const Vm::PassThrough pass(vm);
  dom::Node* activation = nullptr;
  const bool ok = dispatch_event(c, node, window, event, &prevented, !node && !window ? self.as_object() : nullptr, &activation);
  // what a click a script dispatched does when no listener canceled it: the same as the user's (a link is followed, a form submitted, a box checked)
  if (ok && activation && !prevented && (dom::is_connected(activation) || c.pre_activated == activation)) c.owner.activate(activation);
  c.pre_activated = nullptr;
  *result = bool_value(!prevented);
  return ok;
}

// --- Event objects -------------------------------------------------------------------------------------------------------------

bool event_flag(Vm& vm, JsObject* e, const char* name) {
  Value v;
  return vm.get_plain(e, vm.intern(name), &v) && Vm::to_boolean(v);
}

NATIVE(event_prevent_default) {
  if (!self.is_object()) return true;
  JsObject* e = self.as_object();
  if (event_flag(vm, e, "__passive")) return true;
  Value cancelable;
  if (vm.get_plain(e, vm.intern("cancelable"), &cancelable) && Vm::to_boolean(cancelable)) vm.define_named(e, "defaultPrevented", bool_value(true));
  return true;
}

NATIVE(event_stop_propagation) {
  if (self.is_object()) vm.define(self.as_object(), hidden(vm, "__stop"), bool_value(true), 0);
  return true;
}

NATIVE(event_stop_immediate) {
  if (self.is_object()) {
    vm.define(self.as_object(), hidden(vm, "__stop"), bool_value(true), 0);
    vm.define(self.as_object(), hidden(vm, "__stopi"), bool_value(true), 0);
  }
  return true;
}

NATIVE(event_composed_path) {
  Value path;
  if (self.is_object() && vm.get_plain(self.as_object(), hidden(vm, "__path"), &path) && path.is_object()) {
    JsObject* copy = vm.new_array(path.as_object()->length);
    for (uint32_t i = 0; i < path.as_object()->length; ++i) vm.array_push(copy, path.as_object()->items[i]);
    *result = Value::make_object(copy);
  } else {
    *result = Value::make_object(vm.new_array());
  }
  return true;
}

NATIVE(event_init) {   // initEvent(type, bubbles, cancelable) and initCustomEvent(type, bubbles, cancelable, detail)
  if (!self.is_object()) return true;
  JsObject* e = self.as_object();
  if (argc == 0) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'initEvent' on 'Event': 1 argument required, but only 0 present.");
  if (event_flag(vm, e, "__dispatching")) return true;   // (an event that is on its way keeps what it has)
  String type(vm.allocator());
  if (!arg_text(vm, args[0], &type)) return false;
  vm.define(e, hidden(vm, "__stop"), bool_value(false), 0);
  vm.define(e, hidden(vm, "__stopi"), bool_value(false), 0);
  vm.define(e, hidden(vm, "__uninit"), bool_value(false), 0);
  vm.define_named(e, "defaultPrevented", bool_value(false));
  vm.define_named(e, "isTrusted", bool_value(false));
  vm.define_named(e, "target", Value::make_null());
  vm.define_named(e, "srcElement", Value::make_null());
  vm.define_named(e, "type", str_value(vm, type.view()));
  vm.define_named(e, "bubbles", bool_value(Vm::to_boolean(arg_at(args, argc, 1))));
  vm.define_named(e, "cancelable", bool_value(Vm::to_boolean(arg_at(args, argc, 2))));
  if (argc > 3) vm.define_named(e, "detail", args[3]);
  return true;
}

void fill_event(DomBindings::Impl& c, JsObject* e, StringView type, const EventInit& init, bool trusted) {
  Vm& vm = c.vm;
  vm.define_named(e, "type", str_value(vm, type));
  vm.define_named(e, "target", Value::make_null());
  vm.define_named(e, "currentTarget", Value::make_null());
  vm.define_named(e, "srcElement", Value::make_null());
  vm.define_named(e, "bubbles", bool_value(init.bubbles));
  vm.define_named(e, "cancelable", bool_value(init.cancelable));
  vm.define_named(e, "composed", bool_value(trusted && init.composed));   // (events the browser makes cross the borders of shadow trees; the ones scripts make do not unless they say so)
  vm.define_named(e, "defaultPrevented", bool_value(false));
  vm.define_named(e, "eventPhase", num_value(0));
  vm.define_named(e, "isTrusted", bool_value(trusted));
  Value origin;   // (the same clock as performance.now(): milliseconds since the page started)
  vm.get_named(Value::make_object(vm.global()), "__time_origin", &origin);
  vm.define_named(e, "timeStamp", num_value(vm.clock_ms() - (origin.is_number() ? origin.u.number : 0)));
  vm.define_named(e, "detail", num_value(init.detail));
  vm.define_named(e, "clientX", num_value(init.client_x));
  vm.define_named(e, "clientY", num_value(init.client_y));
  vm.define_named(e, "pageX", num_value(init.client_x + init.scroll_x));
  vm.define_named(e, "pageY", num_value(init.client_y + init.scroll_y));
  vm.define_named(e, "screenX", num_value(init.client_x));
  vm.define_named(e, "screenY", num_value(init.client_y));
  vm.define_named(e, "offsetX", num_value(init.has_offset ? init.offset_x : init.client_x));
  vm.define_named(e, "offsetY", num_value(init.has_offset ? init.offset_y : init.client_y));
  vm.define_named(e, "button", num_value(init.button));
  vm.define_named(e, "buttons", num_value(init.buttons));
  vm.define_named(e, "which", num_value(init.button + 1));   // (0: no button)
  vm.define_named(e, "ctrlKey", bool_value(init.ctrl));
  vm.define_named(e, "shiftKey", bool_value(init.shift));
  vm.define_named(e, "altKey", bool_value(init.alt));
  vm.define_named(e, "metaKey", bool_value(false));
  if (init.key[0]) {
    vm.define_named(e, "key", str_value(vm, init.key));
    vm.define_named(e, "code", str_value(vm, init.key));
    vm.define_named(e, "keyCode", num_value(init.key_code));
    vm.define_named(e, "which", num_value(init.key_code));
    vm.define_named(e, "charCode", num_value(0));
    vm.define_named(e, "repeat", bool_value(false));
  }
  if (type.equals("message")) {
    vm.define_named(e, "data", str_value(vm, init.message_data));
    vm.define_named(e, "origin", str_value(vm, init.message_origin));
    vm.define_named(e, "lastEventId", str_value(vm, ""));
    vm.define_named(e, "source", Value::make_null());
    vm.define_named(e, "ports", Value::make_object(vm.new_array()));
  }
  if (type.equals("submit")) vm.define_named(e, "submitter", node_value(c, init.submitter));
}

// new Event(type, init) and the like: `this` is the object the constructor call made.
NATIVE(event_constructor) {
  DomBindings::Impl& c = impl(vm);
  if (!self.is_object()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to construct 'Event': Please use the 'new' operator.");
  JsObject* e = self.as_object();
  String type(vm.allocator());
  if (argc == 0) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to construct 'Event': 1 argument required, but only 0 present.");
  if (!arg_text(vm, args[0], &type)) return false;
  EventInit init;
  init.bubbles = false;
  init.cancelable = false;
  fill_event(c, e, type.view(), init, false);
  // the members of the interfaces of the event that its dictionary did not give have their default values (UIEvent.view is null, WheelEvent.deltaX is 0 ...)
  for (JsObject* p = e->proto; p; p = p->proto) {
    Value defaults;
    if (!vm.get_plain(p, hidden(vm, "__defaults"), &defaults) || !defaults.is_object()) continue;
    JsObject* keys = vm.own_keys(defaults.as_object());
    for (uint32_t i = 0; i < keys->length; ++i) {
      Value v;
      if (vm.get_plain(defaults.as_object(), keys->items[i].as_string(), &v)) vm.define(e, keys->items[i].as_string(), v);
    }
  }
  const Value options = arg_at(args, argc, 1);
  if (options.is_object()) {   // the options become properties of the event (bubbles, cancelable, detail, clientX, key ...)
    JsObject* keys = vm.own_keys(options.as_object());
    for (uint32_t i = 0; i < keys->length; ++i) {
      Value v;
      if (!vm.get(options, keys->items[i].as_string(), &v)) return false;
      vm.define(e, keys->items[i].as_string(), v);
    }
  }
  *result = self;
  return true;
}

NATIVE(do_nothing) { return true; }

// --- Dispatching -----------------------------------------------------------------------------------------------------------------

void report_error(DomBindings::Impl& c, StringView what) {
  Vm& vm = c.vm;
  String text(vm.allocator());
  vm.take_exception(&text);
  if (c.error_count++ == 0) c.first_error.assign(text.view());
  fire_error_event(c, text.view());
  if (vm.host()) {
    String line(vm.allocator());
    line.append("Uncaught ");
    line.append(text.view());
    line.append(" (in ");
    line.append(what);
    line.append(")");
    vm.host()->console(3, line.view());
  }
}

// Calls one function (or object with handleEvent) with the event.
void call_listener(DomBindings::Impl& c, const Value& listener, JsObject* current, const Value& event, StringView type) {
  Vm& vm = c.vm;
  Value fn = listener, self = Value::make_object(current);
  if (!Vm::is_callable(listener)) {
    Value handle;
    if (!vm.get_named(listener, "handleEvent", &handle) || !Vm::is_callable(handle)) return;
    fn = handle;
    self = listener;
  }
  Value ignored;
  if (!vm.call(fn, self, &event, 1, &ignored)) report_error(c, type);
}

// The on<type> handler of a node or the window, if it has one: the property, else the attribute (compiled once).
bool inline_handler(DomBindings::Impl& c, dom::Node* node, JsObject* wrapper, StringView type, Value* out) {
  Vm& vm = c.vm;
  String name(vm.allocator());
  name.append("on");
  // (those of animations are written without the second half: onbegin for beginEvent)
  const bool motion = type == StringView("beginEvent") || type == StringView("endEvent") || type == StringView("repeatEvent");
  name.append(motion ? type.first(type.size() - 5) : type);
  Value v;
  if (vm.get_plain(wrapper, vm.intern(name.view()), &v) && Vm::is_callable(v)) {
    *out = v;
    return true;
  }
  dom::Node* holder = node;
  if (!holder && wrapper == vm.global()) {   // the window's handlers can be attributes of <body> (onload="...")
    holder = c.doc.body();
    if (!(type == StringView("load") || type == StringView("unload") || type == StringView("resize") || type == StringView("scroll") || type == StringView("hashchange") ||
          type == StringView("popstate") || type == StringView("beforeunload") || type == StringView("pageshow") || type == StringView("pagehide")))
      holder = nullptr;
  }
  StringView code;
  if (!holder || !holder->is_element() || !dom::get_attribute(holder, name.view(), &code) || code.empty()) return false;
  JsObject* store = holder->script ? static_cast<JsObject*>(holder->script) : wrapper;
  String cache_name(vm.allocator());
  cache_name.append("__attr_");
  cache_name.append(name.view());
  JsString* cache_key = vm.intern(cache_name.view());
  if (vm.get_plain(store, cache_key, &v)) {
    if (Vm::is_callable(v)) {
      *out = v;
      return true;
    }
    return false;   // (it did not compile: said once)
  }
  Value fn;
  if (c.host.compile_handler(code, &fn) && Vm::is_callable(fn)) {
    vm.define(store, cache_key, fn, 0);
    *out = fn;
    return true;
  }
  vm.define(store, cache_key, bool_value(false), 0);
  return false;
}

enum class Phase { Capture, TargetCapture, Target, Bubble };

// Runs the listeners of `current` for this phase. Returns false when stopImmediatePropagation() was called.
bool invoke(DomBindings::Impl& c, dom::Node* node, JsObject* current, StringView type, Phase phase, const Value& event) {
  Vm& vm = c.vm;
  JsObject* e = event.as_object();
  vm.define_named(e, "currentTarget", Value::make_object(current));
  vm.define_named(e, "eventPhase", num_value(phase == Phase::Capture ? 1 : phase == Phase::Bubble ? 3 : 2));
  {   // what a listener outside a shadow tree sees as the target is the host of the tree the event came from
    Value original;
    if (vm.get_plain(e, vm.intern("__orig"), &original)) {
      dom::Node* t = DomBindings::unwrap(original);
      dom::Node* seen = t;
      for (int guard = 0; seen && guard < 16; ++guard) {
        dom::Node* root = seen;
        while (root->parent) root = root->parent;
        if (root->shadow_host && !(node && dom::contains(root, node))) seen = root->shadow_host;
        else break;
      }
      if (t && seen != t) {
        vm.define_named(e, "target", node_value(c, seen));
        vm.define_named(e, "srcElement", node_value(c, seen));
      } else if (t) {
        vm.define_named(e, "target", original);
        vm.define_named(e, "srcElement", original);
      }
    }
  }
  // the handler property / attribute runs with the non-capturing listeners
  if (phase == Phase::Target || phase == Phase::Bubble) {
    Value handler;
    if (inline_handler(c, node, current, type, &handler)) {
      Value returned;
      if (!vm.call(handler, Value::make_object(current), &event, 1, &returned)) {
        report_error(c, type);
      } else if (!returned.is_nullish() && type != StringView("error")) {   // what an on<type> handler returns: false cancels; for beforeunload any value asks
        Value cancelable;
        const bool before_unload = type == StringView("beforeunload");
        if ((before_unload || (returned.is_bool() && !Vm::to_boolean(returned))) && vm.get_plain(e, vm.intern("cancelable"), &cancelable) && Vm::to_boolean(cancelable)) {
          vm.define_named(e, "defaultPrevented", bool_value(true));
          if (before_unload && returned.is_string()) vm.define_named(e, "returnValue", returned);
        }
      }
      if (event_flag(vm, e, "__stopi")) return false;
    }
  }
  // The listeners as they are now (a copy: listeners may add and remove listeners while this runs). The collector may run in the listeners, so the copy is kept
  // where it can see it - on the event, in __keep - and the list is looked up again after each one instead of kept in a variable.
  auto current_list = [&]() -> JsObject* {
    JsObject* l = listeners_of(vm, current, false);
    Value list_value;
    return l && vm.get_plain(l, vm.intern(type), &list_value) && list_value.is_object() ? list_value.as_object() : nullptr;
  };
  JsObject* list = current_list();
  if ((!list || list->length == 0) && c.wheel_old_name && type.equals("wheel") && event_flag(vm, e, "isTrusted")) {   // nothing here listens for `wheel`: it is a mousewheel, as it was once called
    vm.define_named(e, "type", str_value(vm, "mousewheel"));
    const bool go_on = invoke(c, node, current, "mousewheel", phase, event);
    vm.define_named(e, "type", str_value(vm, "wheel"));
    return go_on;
  }
  if (!list) return true;
  JsObject* entries = vm.new_array(list->length);
  if (!entries) return false;
  for (uint32_t i = 0; i < list->length; ++i) vm.array_push(entries, list->items[i]);
  JsObject* keep = nullptr;
  {
    Value keep_value;
    if (vm.get_plain(e, vm.intern("__keep"), &keep_value) && keep_value.is_object()) keep = keep_value.as_object();
    else if ((keep = vm.new_array()) != nullptr) vm.define(e, vm.intern("__keep"), Value::make_object(keep), kWritable);
  }
  if (!keep || !vm.array_push(keep, Value::make_object(entries))) return false;
  const uint32_t kept_at = keep->length - 1;
  bool go_on = true;
  for (uint32_t i = 0; i < entries->length && go_on; ++i) {
    JsObject* entry = entries->items[i].as_object();
    const bool capture = Vm::to_boolean(entry->items[1]);
    if ((phase == Phase::Capture || phase == Phase::TargetCapture) != capture) continue;
    list = current_list();
    bool still = false;
    for (uint32_t k = 0; list && k < list->length && !still; ++k) still = list->items[k].as_object() == entry;
    if (!still) continue;   // (removed meanwhile)
    if (Vm::to_boolean(entry->items[2])) {   // once: gone before it runs
      for (uint32_t k = 0; k < list->length; ++k) {
        if (list->items[k].as_object() == entry) {
          for (uint32_t m = k + 1; m < list->length; ++m) list->items[m - 1] = list->items[m];
          --list->length;
          break;
        }
      }
    }
    const bool passive = entry->length > 3 && Vm::to_boolean(entry->items[3]);   // (a passive listener's preventDefault() does nothing)
    if (passive) vm.define(e, vm.intern("__passive"), bool_value(true), 0);
    call_listener(c, entry->items[0], current, event, type);
    if (passive) vm.define(e, vm.intern("__passive"), bool_value(false), 0);
    if (event_flag(vm, e, "__stopi")) go_on = false;
  }
  if (keep->length > kept_at) keep->length = kept_at;   // (the copy is let go)
  return go_on;
}

}  // namespace

Value make_event(DomBindings::Impl& c, StringView type, const EventInit& init, JsObject* proto) {
  Vm& vm = c.vm;
  const char* interface = nullptr;   // (what the browser fires is an object of the interface of its type: a click is a PointerEvent, a keydown a KeyboardEvent)
  if (!proto) {
    if (type.equals("click") || type.equals("auxclick") || type.equals("contextmenu") || type.starts_with("pointer")) interface = "PointerEvent";
    else if (type.equals("dblclick") || type.starts_with("mouse")) interface = type.equals("mousewheel") ? "WheelEvent" : "MouseEvent";
    else if (type.equals("keydown") || type.equals("keyup") || type.equals("keypress")) interface = "KeyboardEvent";
    else if (type.equals("focus") || type.equals("blur") || type.equals("focusin") || type.equals("focusout")) interface = "FocusEvent";
    else if (type.equals("input") || type.equals("beforeinput")) interface = "InputEvent";
    else if (type.equals("wheel")) interface = "WheelEvent";
    else if (type.starts_with("touch")) interface = "TouchEvent";
    Value ctor, p;
    if (interface && vm.get_named(Value::make_object(vm.global()), interface, &ctor) && ctor.is_object() && vm.get_plain(ctor.as_object(), vm.prototype_name(), &p) && p.is_object())
      proto = p.as_object();
  }
  JsObject* e = vm.new_object(proto ? proto : c.event_proto);
  fill_event(c, e, type, init, true);
  if (interface) {
    vm.define_named(e, "view", Value::make_object(vm.global()));
    vm.define_named(e, "relatedTarget", init.related ? node_value(c, init.related) : Value::make_null());
    if (StringView(interface).equals("MouseEvent") || StringView(interface).equals("PointerEvent")) {
      vm.define_named(e, "movementX", num_value(init.movement_x));
      vm.define_named(e, "movementY", num_value(init.movement_y));
    }
    if (type.equals("wheel")) {
      vm.define_named(e, "deltaX", num_value(init.wheel_x));
      vm.define_named(e, "deltaY", num_value(init.wheel_y));
      vm.define_named(e, "deltaZ", num_value(0));
      vm.define_named(e, "deltaMode", num_value(0));   // (pixels)
      const double old_x = init.wheel_x * -1.2, old_y = init.wheel_y * -1.2;   // (what it was called before: 120 for a notch, up is positive)
      vm.define_named(e, "wheelDeltaX", num_value(old_x));
      vm.define_named(e, "wheelDeltaY", num_value(old_y));
      vm.define_named(e, "wheelDelta", num_value(old_y != 0 ? old_y : old_x));
      vm.define_named(e, "which", num_value(0));
    }
    if (StringView(interface).equals("PointerEvent")) {
      vm.define_named(e, "pointerId", num_value(1));
      vm.define_named(e, "pointerType", str_value(vm, "mouse"));
      vm.define_named(e, "isPrimary", bool_value(true));
      vm.define_named(e, "width", num_value(1));
      vm.define_named(e, "height", num_value(1));
      vm.define_named(e, "pressure", num_value(init.buttons != 0 ? 0.5 : 0));
    }
  }
  return Value::make_object(e);
}

// A click (a MouseEvent, from the browser or from a script) is what activates things.
static bool is_mouse_event(DomBindings::Impl& c, JsObject* e) {
  Vm& vm = c.vm;
  Value ctor, p;
  if (!vm.get_named(Value::make_object(vm.global()), "MouseEvent", &ctor) || !ctor.is_object() || !vm.get_plain(ctor.as_object(), vm.prototype_name(), &p) || !p.is_object()) return false;
  for (JsObject* at = e->proto; at; at = at->proto)
    if (at == p.as_object()) return true;
  return false;
}

static bool has_activation_behavior(const dom::Node* n) {
  if (!n->is_element()) return false;
  if (n->is_tag("input")) return dom::input_type(n) != dom::InputType::Hidden;
  if (n->is_tag("button") || n->is_tag("label")) return true;
  if (n->is_tag("a") || n->is_tag("area")) return dom::has_attribute(n, "href");
  return n->is_tag("summary") && n->parent && n->parent->is_tag("details");
}

bool dispatch_event(DomBindings::Impl& c, dom::Node* target, bool target_is_window, const Value& event, bool* prevented, JsObject* object_target, dom::Node** activation_target) {
  Vm& vm = c.vm;
  JsObject* e = event.as_object();
  String type(vm.allocator());
  Value type_value;
  vm.get_named(event, "type", &type_value);
  if (!arg_text(vm, type_value, &type)) {
    report_error(c, "dispatchEvent");
    return true;
  }
  // the path from the target out to the window (an event that is not composed stops at the root of the shadow tree it started in)
  Value composed_value;
  vm.get_named(event, "composed", &composed_value);
  const bool composed = Vm::to_boolean(composed_value);
  List<dom::Node*> nodes(vm.allocator());
  if (!target_is_window)
    for (dom::Node* n = target; n && nodes.count() < 4096; n = dom::event_parent(n)) {
      nodes.push_back(n);
      if (!composed && !n->parent && n->shadow_host) break;
    }
  JsObject* path = vm.new_array(static_cast<uint32_t>(nodes.count()) + 1);
  if (object_target) vm.array_push(path, Value::make_object(object_target));   // (a script object that is an event target: it is the whole path)
  for (uint64_t i = 0; i < nodes.count(); ++i) vm.array_push(path, node_value(c, nodes[i]));
  // (the window is on the path of events that go through the document, but not of load, which is the window's)
  const bool to_window = target_is_window || (nodes.count() && nodes[nodes.count() - 1]->type == dom::NodeType::Document);
  if (to_window) vm.array_push(path, Value::make_object(vm.global()));
  vm.define(e, vm.intern("__path"), Value::make_object(path), 0);
  JsObject* keep = nullptr;   // (the path is used after the listeners ran: kept where the collector sees it, even if one dispatches this event again)
  {
    Value keep_value;
    if (vm.get_plain(e, vm.intern("__keep"), &keep_value) && keep_value.is_object()) keep = keep_value.as_object();
    else if ((keep = vm.new_array()) != nullptr) vm.define(e, vm.intern("__keep"), Value::make_object(keep), kWritable);
  }
  if (!keep || !vm.array_push(keep, Value::make_object(path))) {
    report_error(c, "dispatchEvent");
    return true;
  }
  const uint32_t kept_at = keep->length - 1;
  vm.define(e, vm.intern("__orig"), path->length ? path->items[0] : Value::make_null(), 0);
  vm.define(e, vm.intern("__dispatching"), bool_value(true), 0);
  // A click on a checkbox or a radio button changes it before the listeners run (they see the new state: frameworks read `checked` in their click
  // listeners), and a listener that cancels the click puts the old state back.
  dom::Node* activation = nullptr;
  bool was_checked = false, was_indeterminate = false;
  dom::Node* was_radio = nullptr;
  if (type.view().equals("click") && !target_is_window && is_mouse_event(c, e)) {
    Value bubbles_now;
    vm.get_named(event, "bubbles", &bubbles_now);
    for (uint64_t i = 0; i < nodes.count() && !activation; ++i) {
      if (has_activation_behavior(nodes[i])) activation = nodes[i];
      if (!Vm::to_boolean(bubbles_now)) break;
    }
    c.pre_activated = nullptr;
    if (activation && activation->is_tag("input") && dom::input_type(activation) == dom::InputType::Checkbox) {
      was_checked = dom::is_checked(activation);
      was_indeterminate = activation->form_state & dom::kFormIndeterminate;
      activation->form_state &= static_cast<uint16_t>(~dom::kFormIndeterminate);
      dom::set_checked(activation, !was_checked);
    } else if (activation && activation->is_tag("input") && dom::input_type(activation) == dom::InputType::Radio) {
      was_checked = dom::is_checked(activation);
      was_radio = dom::checked_radio_of_group(activation);
      dom::set_checked(activation, true);
    }
  }
  if (activation_target) *activation_target = activation;
  vm.define_named(e, "target", path->length ? path->items[0] : Value::make_null());
  vm.define_named(e, "srcElement", path->length ? path->items[0] : Value::make_null());
  Value bubbles_value;
  vm.get_named(event, "bubbles", &bubbles_value);
  const bool bubbles = Vm::to_boolean(bubbles_value);
  if (target && !target_is_window) c.host.event_passes(target, type.view(), bubbles);
  auto node_at = [&](uint32_t i) -> dom::Node* { return i < nodes.count() ? nodes[i] : nullptr; };
  // window.event is the event being handled (unless the page has a variable `event` of its own)
  JsObject* global = vm.global();
  Value event_before, event_ours;
  const bool had_event = vm.get_plain(global, vm.intern("event"), &event_before);
  vm.get_plain(global, vm.intern("__window_event"), &event_ours);
  // (a worker has no `event`)
  const bool show_event = !c.host.worker_scope() && (!had_event || event_before.is_undefined() || (event_before.is_object() && event_ours.is_object() && event_before.as_object() == event_ours.as_object()));
  if (show_event) {
    vm.define(global, vm.intern("event"), event, kWritable);
    vm.define(global, vm.intern("__window_event"), event, kWritable);
  }
  bool stopped = event_flag(vm, e, "__stop");   // (stopPropagation() before the dispatch: no listener runs)
  for (uint32_t i = path->length; i > 1 && !stopped; --i) {   // capture: from the outside in
    JsObject* current = path->items[i - 1].as_object();
    invoke(c, node_at(i - 1), current, type.view(), Phase::Capture, event);
    stopped = event_flag(vm, e, "__stop");
  }
  if (!stopped && path->length > 0) {
    JsObject* current = path->items[0].as_object();
    if (invoke(c, node_at(0), current, type.view(), Phase::TargetCapture, event)) {   // (capturing listeners of the target, then the others)
      invoke(c, node_at(0), current, type.view(), Phase::Target, event);
    }
    stopped = event_flag(vm, e, "__stop");
  }
  for (uint32_t i = 1; bubbles && i < path->length && !stopped; ++i) {   // bubble: from the inside out
    JsObject* current = path->items[i].as_object();
    invoke(c, node_at(i), current, type.view(), Phase::Bubble, event);
    stopped = event_flag(vm, e, "__stop");
  }
  vm.define_named(e, "currentTarget", Value::make_null());
  vm.define_named(e, "eventPhase", num_value(0));
  if (path->length) {
    vm.define_named(e, "target", path->items[0]);
    vm.define_named(e, "srcElement", path->items[0]);
  }
  if (keep->length > kept_at) keep->length = kept_at;
  if (show_event) {
    Value now;
    if (vm.get_plain(global, vm.intern("event"), &now) && now.is_object() && now.as_object() == e) {   // (still ours: a listener may have assigned to it)
      vm.define(global, vm.intern("event"), had_event ? event_before : Value(), kWritable);
      vm.define(global, vm.intern("__window_event"), had_event ? event_before : Value(), kWritable);
    }
  }
  vm.define(e, vm.intern("__dispatching"), bool_value(false), 0);
  vm.define(e, vm.intern("__stop"), bool_value(false), 0);
  vm.define(e, vm.intern("__stopi"), bool_value(false), 0);
  Value dp;
  vm.get_named(event, "defaultPrevented", &dp);
  *prevented = Vm::to_boolean(dp);
  if (activation && activation->is_tag("input")) {
    const dom::InputType kind = dom::input_type(activation);
    if (kind == dom::InputType::Checkbox || kind == dom::InputType::Radio) {
      if (*prevented) {   // canceled: as it was
        if (kind == dom::InputType::Checkbox) {
          dom::set_checked(activation, was_checked);
          if (was_indeterminate) activation->form_state |= dom::kFormIndeterminate;
        } else {
          dom::set_checked(activation, was_checked);
          if (was_radio && was_radio != activation) dom::set_checked(was_radio, true);
        }
      } else {
        c.pre_activated = activation;   // (what a click does to this control is done: Page::activate_control leaves it)
        if (dom::is_connected(activation) && (kind == dom::InputType::Checkbox || !was_checked)) {
          EventInit changed;
          changed.cancelable = false;
          c.owner.dispatch(activation, "input", changed);
          c.owner.dispatch(activation, "change", changed);
        }
      }
    }
  }
  return true;
}

NATIVE(el_click) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* node = node_of(self);
  if (!node) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  if (dom::is_listed_control(node) && dom::is_disabled(node)) return true;   // (a disabled control is not clicked)
  EventInit init;
  if (c.owner.dispatch(node, "click", init)) c.owner.activate(node);
  c.pre_activated = nullptr;
  return true;
}

// element.setPointerCapture(id), releasePointerCapture(id), hasPointerCapture(id). There is one pointer, the mouse, and its id is 1.
static bool captured_pointer(Vm& vm, const Value& self, uint32_t argc, dom::Node** node) {
  *node = node_of(self);
  if (!*node || !(*node)->is_element()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  if (argc == 0) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "1 argument required, but only 0 present.");
  return true;
}

NATIVE(el_set_pointer_capture) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* node;
  if (!captured_pointer(vm, self, argc, &node)) return false;
  double id;
  if (!vm.to_number(args[0], &id)) return false;
  if (id != 1) [[unlikely]] return throw_dom(vm, "NotFoundError", "Failed to execute 'setPointerCapture' on 'Element': No active pointer with the given id is found.");
  if (!dom::is_connected(node)) [[unlikely]] return throw_dom(vm, "InvalidStateError", "Failed to execute 'setPointerCapture' on 'Element': The element is not in the document.");
  if (c.pointer_buttons != 0) c.pointer_capture = node->serial;   // (without a button held there is nothing to capture)
  return true;
}

NATIVE(el_release_pointer_capture) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* node;
  if (!captured_pointer(vm, self, argc, &node)) return false;
  double id;
  if (!vm.to_number(args[0], &id)) return false;
  if (id != 1) [[unlikely]] return throw_dom(vm, "NotFoundError", "Failed to execute 'releasePointerCapture' on 'Element': No active pointer with the given id is found.");
  if (c.pointer_capture == node->serial) c.pointer_capture = 0;
  return true;
}

NATIVE(el_has_pointer_capture) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* node;
  if (!captured_pointer(vm, self, argc, &node)) return false;
  double id;
  if (!vm.to_number(args[0], &id)) return false;
  *result = bool_value(id == 1 && c.pointer_capture == node->serial);
  return true;
}

NATIVE(doc_create_event) {
  DomBindings::Impl& c = impl(vm);
  EventInit init;
  init.bubbles = init.cancelable = false;
  *result = make_event(c, "", init);
  vm.define(result->as_object(), hidden(vm, "__uninit"), bool_value(true), 0);   // (not to be dispatched before initEvent())
  vm.define_named(result->as_object(), "isTrusted", bool_value(false));
  return true;
}

bool install_events(DomBindings::Impl& c) {
  Vm& vm = c.vm;
  JsObject* g = vm.global();
  Value target_proto;
  vm.get_named(Value::make_object(g), "__event_target_proto", &target_proto);
  JsObject* tp = target_proto.as_object();
  vm.define_native(tp, "addEventListener", add_event_listener, 2);
  vm.define_native(tp, "removeEventListener", remove_event_listener, 2);
  vm.define_native(tp, "dispatchEvent", dispatch_event_native, 1);
  vm.define_native(c.element_proto, "click", el_click, 0);
  vm.define_native(c.element_proto, "setPointerCapture", el_set_pointer_capture, 1);
  vm.define_native(c.element_proto, "releasePointerCapture", el_release_pointer_capture, 1);
  vm.define_native(c.element_proto, "hasPointerCapture", el_has_pointer_capture, 1);
  vm.define_native(c.document_proto, "createEvent", doc_create_event, 1);
  // The window is an event target too: it inherits these through Window.prototype. (The bare script engine gave the global stand-ins of its own: they go.)
  vm.delete_property(g, vm.intern("addEventListener"));
  vm.delete_property(g, vm.intern("removeEventListener"));

  vm.define_named(g, "event", Value(), kWritable);   // (window.event: the event being handled, undefined between dispatches)
  c.event_proto = vm.new_plain();
  vm.define_native(c.event_proto, "preventDefault", event_prevent_default, 0);
  vm.define_native(c.event_proto, "stopPropagation", event_stop_propagation, 0);
  vm.define_native(c.event_proto, "stopImmediatePropagation", event_stop_immediate, 0);
  vm.define_native(c.event_proto, "composedPath", event_composed_path, 0);
  vm.define_native(c.event_proto, "initEvent", event_init, 3);
  vm.define_native(c.event_proto, "initCustomEvent", event_init, 4);
  static const char* const kEventClasses[] = {"Event", "CustomEvent", "UIEvent", "MouseEvent", "KeyboardEvent", "FocusEvent", "InputEvent", "PointerEvent", "WheelEvent", "TouchEvent",
                                              "MessageEvent", "ErrorEvent", "HashChangeEvent", "PopStateEvent", "StorageEvent", "ProgressEvent", "AnimationEvent", "TransitionEvent"};
  // what the members of each interface are when the dictionary of the constructor does not give them: name=value pairs (null, a number, "" or false)
  static const struct { const char* name; const char* defaults; } kDefaults[] = {
      {"UIEvent", "view=null detail=0 which=0"},
      {"MouseEvent", "relatedTarget=null movementX=0 movementY=0"},
      {"FocusEvent", "relatedTarget=null"},
      {"KeyboardEvent", "key= code= location=0 repeat=false isComposing=false charCode=0 keyCode=0"},
      {"InputEvent", "data=null inputType= isComposing=false dataTransfer=null"},
      {"WheelEvent", "deltaX=0 deltaY=0 deltaZ=0 deltaMode=0"},
      {"PointerEvent", "pointerId=0 width=1 height=1 pressure=0 tangentialPressure=0 tiltX=0 tiltY=0 twist=0 pointerType= isPrimary=false"},
      {"MessageEvent", "data=null origin= lastEventId= source=null"},
      {"ErrorEvent", "message= filename= lineno=0 colno=0"},
      {"HashChangeEvent", "oldURL= newURL="},
      {"PopStateEvent", "state=null"},
      {"StorageEvent", "key=null oldValue=null newValue=null url= storageArea=null"},
      {"ProgressEvent", "lengthComputable=false loaded=0 total=0"},
      {"AnimationEvent", "animationName= elapsedTime=0 pseudoElement="},
      {"TransitionEvent", "propertyName= elapsedTime=0 pseudoElement="},
  };
  for (const char* name : kEventClasses) {
    JsObject* f = vm.new_native(event_constructor, name, 1);
    JsObject* proto = StringView(name).equals("Event") ? c.event_proto : vm.new_object(c.event_proto);
    for (const auto& row : kDefaults) {
      if (!StringView(name).equals(row.name)) continue;
      JsObject* defaults = vm.new_plain();
      StringView rest(row.defaults);
      while (!rest.empty()) {
        const uint64_t space = rest.find(' '), end = space == StringView::npos ? rest.size() : space;
        const StringView pair = rest.substr(0, end);
        const uint64_t eq = pair.find('=');
        const StringView key = pair.substr(0, eq), text = pair.substr(eq + 1);
        uint64_t number = 0;
        const Value value = text.equals("null") ? Value::make_null() : text.equals("false") ? bool_value(false) : text.empty() ? str_value(vm, "") : num_value(text.parse_uint(&number) ? static_cast<double>(number) : 0);
        vm.define(defaults, vm.intern(key), value);
        rest = end < rest.size() ? rest.substr(end + 1) : StringView();
      }
      vm.define(proto, hidden(vm, "__defaults"), Value::make_object(defaults), 0);
    }
    vm.define(f, vm.prototype_name(), Value::make_object(proto), kNonConfigurable);
    vm.define(proto, vm.intern("constructor"), Value::make_object(f), kWritable);
    vm.define_named(g, name, Value::make_object(f), kWritable);
  }
  return !vm.halted();
}

uint32_t listener_count(DomBindings::Impl& c, JsObject* target, StringView type) {
  JsObject* l = listeners_of(c.vm, target, false);
  Value v;
  return l && c.vm.get_plain(l, c.vm.intern(type), &v) && v.is_object() ? v.as_object()->length : 0;
}

WheelInterest wheel_interest(DomBindings::Impl& c) {
  if (c.wheel_asked || c.doc.has_wheel_handler) return WheelInterest::Asked;
  Value v;
  return c.wheel_told || inline_handler(c, nullptr, c.vm.global(), "wheel", &v) ? WheelInterest::Told : WheelInterest::None;
}

bool hears_keys(DomBindings::Impl& c) {
  const auto waits = [&](dom::Node* node, JsObject* target, uint32_t own) {
    Value v;
    for (const char* type : {"keydown", "keypress", "keyup"}) {
      if (listener_count(c, target, type) > own || inline_handler(c, node, target, type, &v)) return true;
      own = 0;
    }
    return false;
  };
  if (waits(nullptr, c.vm.global(), c.own_keydown)) return true;
  for (dom::Node* n : {c.doc.root(), c.doc.document_element(), c.doc.body()}) {
    const Value wrapper = n ? node_value(c, n) : Value();
    if (wrapper.is_object() && waits(n, wrapper.as_object(), 0)) return true;
  }
  return false;
}

}  // namespace bind

// --- What the page offers -------------------------------------------------------------------------------------------------------

dom::Node* DomBindings::take_pre_activated() {
  dom::Node* node = impl_->pre_activated;
  impl_->pre_activated = nullptr;
  return node;
}

void DomBindings::activate(dom::Node* node) {
  Impl& c = *impl_;
  using namespace bind;
  if (node && c.host.activate_control(node)) return;   // (a form control, a label, an option)
  // the nearest link
  for (dom::Node* n = node; n && n->is_element(); n = n->parent) {
    StringView href;
    if ((n->is_tag("a") || n->is_tag("area")) && dom::get_attribute(n, "href", &href) && !href.empty()) {
      if (href.starts_with("javascript:")) {
        Value fn;
        vm_.hold_collector();
        if (c.host.compile_handler(href.substr(11), &fn)) {
          Value ignored;
          if (!vm_.call(fn, Value::make_object(vm_.global()), nullptr, 0, &ignored)) {
            String text(vm_.allocator());
            vm_.take_exception(&text);
            if (c.error_count++ == 0) c.first_error.assign(text.view());
            fire_error_event(c, text.view());
          }
        }
        vm_.release_collector();
        return;
      }
      String target(vm_.allocator());
      if (href.starts_with('#') && without_fragment(c.host.base_address()).equals(without_fragment(c.host.address()))) {
        c.host.set_hash(href);
      } else if (resolve_reference(vm_.allocator(), c.host.base_address(), href, &target)) {
        if (href.starts_with('#')) {   // (with a <base> of another page this is a place in that one)
          const uint64_t old = target.view().find('#');
          if (old != StringView::npos) target.truncate(old);
          target.append(href);
        }
        c.host.navigate_target(target.view(), dom::browsing_target(n), dom::opens_without_opener(n));
      }
      return;
    }
  }
}

}  // namespace browser
