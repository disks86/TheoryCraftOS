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

// Pictures, videos and canvases for scripts: the properties and methods of <img>, <video> and <canvas> elements, the canvas "2d" context (state, paths,
// gradients, patterns, text, images, pixels), ImageData, Path2D, OffscreenCanvas and the byte arrays that ImageData uses. The drawing itself is in
// Canvas.cpp, the pictures and videos behind the elements in Objects.cpp.
#include <initializer_list>
#include "Browser/Css.hpp"
#include "Browser/DomBindingsInternal.hpp"
#include "Browser/Objects.hpp"
#include "Browser/Url.hpp"
#include "Media/ImageCodecs.hpp"
#include "Script/TypedArray.hpp"
#include "Utility/ByteText.hpp"
#include "Utility/Move.hpp"

namespace browser {
namespace bind {

namespace {

#define NATIVE(name) bool name(Vm& vm, const Value& self, const Value* args, uint32_t argc, Value* result)
#define IS(text) k.equals(text)

constexpr double kPi = 3.14159265358979323846;

PageObjects& objs(Vm& vm) { return impl(vm).host.objects(); }

double nan_value() {
  const uint64_t bits = 0x7FF8000000000000ull;
  double d;
  __builtin_memcpy(&d, &bits, sizeof d);
  return d;
}
bool finite(double d) { return d == d && d - d == 0; }

bool arg_number(Vm& vm, const Value* args, uint32_t argc, uint32_t i, double* out) { return vm.to_number(arg_at(args, argc, i), out); }

bool need_args(Vm& vm, uint32_t argc, uint32_t n, const char* function) {
  if (argc >= n) return true;
  String m(vm.allocator());
  m.append("Failed to execute '");
  m.append(function);
  m.append("': ");
  m.append_uint(n);
  m.append(n == 1 ? " argument required, but only " : " arguments required, but only ");
  m.append_uint(argc);
  m.append(" present.");
  return vm.throw_error(ErrorKind::TypeError, m.view());
}

JsString* key_of(Vm& vm, const char* name) { return vm.key(name); }

// --- Byte arrays: the script engine's Uint8ClampedArray and Uint8Array (Script/TypedArray.hpp); these helpers make and read them.

bool is_bytes(const Value& v) { return is_typed_array(v); }

// A byte array of `length` zeros (or of `bytes`).
JsObject* make_bytes(DomBindings::Impl& c, StringView bytes, bool clamped) { return new_typed_array(c.vm, clamped ? ArrayKind::Uint8Clamped : ArrayKind::Uint8, bytes); }

JsObject* make_zero_bytes(DomBindings::Impl& c, uint64_t length, bool clamped) { return new_zero_typed_array(c.vm, clamped ? ArrayKind::Uint8Clamped : ArrayKind::Uint8, length); }

// --- ImageData: { width, height, data, colorSpace }

NATIVE(image_data_constructor) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  JsObject* data = nullptr;
  double w = 0, h = 0;
  if (is_bytes(arg_at(args, argc, 0))) {
    if (!arg_number(vm, args, argc, 1, &w)) return false;
    ArrayView<uint8_t> view;
    typed_array_bytes(args[0], &view);
    const uint64_t byte_count = view.size();
    if (!(w >= 1) || byte_count % 4 != 0 || (byte_count / 4) % static_cast<uint32_t>(w) != 0) [[unlikely]]
      return throw_dom(vm, "InvalidStateError", "The input data length is not a multiple of (4 * width).");
    h = static_cast<double>(byte_count / 4) / w;
    if (argc > 2 && !args[2].is_undefined() && !vm.to_number(args[2], &h)) return false;
    data = args[0].as_object();
  } else {
    if (!need_args(vm, argc, 2, "ImageData") || !arg_number(vm, args, argc, 0, &w) || !arg_number(vm, args, argc, 1, &h)) return false;
    if (!(w >= 1) || !(h >= 1) || w * h > 16.0 * 1024 * 1024) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The source width or height is zero or too large.");
    data = make_zero_bytes(c, static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4, true);
    if (!data) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
  }
  JsObject* o = vm.new_object(c.image_data_proto);
  vm.define_named(o, "width", num_value(w));
  vm.define_named(o, "height", num_value(h));
  vm.define_named(o, "data", Value::make_object(data));
  vm.define_named(o, "colorSpace", str_value(vm, "srgb"));
  *result = Value::make_object(o);
  return true;
}

// The pixels of an ImageData as 0xAARRGGBB; false (with an error thrown) if it is not one.
bool read_image_data(Vm& vm, const Value& v, uint32_t* w, uint32_t* h, List<uint32_t>* pixels) {
  if (!v.is_object()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "parameter 1 is not of type 'ImageData'.");
  Value wv, hv, dv;
  if (!vm.get_named(v, "width", &wv) || !vm.get_named(v, "height", &hv) || !vm.get_named(v, "data", &dv)) return false;
  double dw, dh;
  if (!vm.to_number(wv, &dw) || !vm.to_number(hv, &dh)) return false;
  if (!(dw >= 1) || !(dh >= 1) || !is_bytes(dv) || dw * dh > 16.0 * 1024 * 1024) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "parameter 1 is not of type 'ImageData'.");
  *w = static_cast<uint32_t>(dw);
  *h = static_cast<uint32_t>(dh);
  ArrayView<uint8_t> d;
  typed_array_bytes(dv, &d);
  if (d.size() < uint64_t{*w} * *h * 4) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "parameter 1 is not of type 'ImageData'.");
  if (!pixels->reserve(uint64_t{*w} * *h)) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
  for (uint64_t i = 0; i < uint64_t{*w} * *h; ++i)
    pixels->push_back((uint32_t{d[i * 4 + 3]} << 24) | (uint32_t{d[i * 4]} << 16) | (uint32_t{d[i * 4 + 1]} << 8) | d[i * 4 + 2]);
  return true;
}

// --- Base64 and the picture formats toDataURL writes --------------------------------------------------------------------------------

void base64_encode(ConstByteView bytes, String* out) {
  static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (uint64_t i = 0; i < bytes.size(); i += 3) {
    const uint32_t b0 = bytes[i], b1 = i + 1 < bytes.size() ? bytes[i + 1] : 0, b2 = i + 2 < bytes.size() ? bytes[i + 2] : 0;
    const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
    out->push_back(kAlphabet[(v >> 18) & 63]);
    out->push_back(kAlphabet[(v >> 12) & 63]);
    out->push_back(i + 1 < bytes.size() ? kAlphabet[(v >> 6) & 63] : '=');
    out->push_back(i + 2 < bytes.size() ? kAlphabet[v & 63] : '=');
  }
}

// --- Thenables: what canvas.toBlob() hands back, something that .then() and .catch() work on -------------------------

NATIVE(thenable_then) {
  const Value fn = arg_at(args, argc, 0);
  if (Vm::is_callable(fn)) {
    Value ignored;
    const Value undefined;
    if (!vm.call(fn, Value(), &undefined, 1, &ignored)) return false;
  }
  *result = self;
  return true;
}
NATIVE(thenable_catch) {
  (void)vm;
  (void)args;
  (void)argc;
  *result = self;
  return true;
}
NATIVE(thenable_finally) {
  const Value fn = arg_at(args, argc, 0);
  if (Vm::is_callable(fn)) {
    Value ignored;
    if (!vm.call(fn, Value(), nullptr, 0, &ignored)) return false;
  }
  *result = self;
  return true;
}

Value make_thenable(DomBindings::Impl& c) { return Value::make_object(c.vm.new_object(c.thenable_proto)); }

// A TimeRanges: one range, 0 to `end` (none when `end` is 0).
// The boundaries, [start 0, end 0, start 1 ...], under a hidden key (a page that writes `length` or anything else changes nothing); null for what is not a
// TimeRanges.
JsObject* range_edges(Vm& vm, const Value& self) {
  Value edges;
  if (!self.is_object() || !vm.get_plain(self.as_object(), vm.key("__edges"), &edges) || !edges.is_object() || edges.as_object()->okind != ObjKind::Array) return nullptr;
  return edges.as_object();
}

bool range_index(Vm& vm, const Value& self, uint32_t* index_out, const Value* args, uint32_t argc, const char* function) {
  JsObject* edges = range_edges(vm, self);
  if (!edges) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  if (!need_args(vm, argc, 1, function)) return false;
  double index;
  const double length = edges->length / 2;
  if (!arg_number(vm, args, argc, 0, &index)) return false;
  if (index_out) *index_out = index >= 0 && index < 4294967295.0 ? static_cast<uint32_t>(index) : 0;
  if (!(index >= 0 && index < length)) [[unlikely]] {
    String m(vm.allocator());
    m.append("Failed to execute '");
    m.append(function);
    m.append("' on 'TimeRanges': The index provided (");
    m.append_uint(index >= 0 && index < 4294967295.0 ? static_cast<uint64_t>(index) : 0);
    m.append(") is greater than or equal to the maximum bound (");
    m.append_uint(static_cast<uint64_t>(length));
    m.append(").");
    return throw_dom(vm, "IndexSizeError", m.view());
  }
  return true;
}
bool range_edge(Vm& vm, const Value& self, const Value* args, uint32_t argc, const char* function, char which, Value* result) {
  uint32_t index = 0;
  if (!range_index(vm, self, &index, args, argc, function)) return false;
  const JsObject* edges = range_edges(vm, self);
  const uint64_t at = uint64_t{index} * 2 + (which == 'e');
  *result = edges && at < edges->length ? edges->items[at] : Value();
  return true;
}
NATIVE(ranges_start) { return range_edge(vm, self, args, argc, "start", 's', result); }
NATIVE(ranges_end) { return range_edge(vm, self, args, argc, "end", 'e', result); }

// element.error: a MediaError (the code is what MediaError.MEDIA_ERR_* says).
Value make_media_error(DomBindings::Impl& c, uint32_t code) {
  Vm& vm = c.vm;
  JsObject* o = vm.new_object(c.media_error_proto);
  vm.define_named(o, "code", num_value(code));
  vm.define_named(o, "message", str_value(vm, code == 4 ? "MEDIA_ELEMENT_ERROR: Format error" : "MEDIA_ELEMENT_ERROR: Media error"));
  return Value::make_object(o);
}

}  // namespace

Value make_time_ranges(DomBindings::Impl& c, const double* pairs, uint32_t count) {
  Vm& vm = c.vm;
  JsObject* o = vm.new_object(c.time_ranges_proto);
  JsObject* edges = vm.new_array(count * 2);
  if (!o || !edges) [[unlikely]] return Value::make_null();
  vm.define_named(o, "length", num_value(count));
  for (uint32_t i = 0; i < count * 2; ++i) vm.array_push(edges, num_value(pairs[i]));
  vm.define(o, vm.key("__edges"), Value::make_object(edges), 0);
  return Value::make_object(o);
}

namespace {

Value make_ranges(DomBindings::Impl& c, double end) {
  const double pair[2] = {0, end};
  return make_time_ranges(c, pair, end > 0 ? 1 : 0);
}

// --- Element properties --------------------------------------------------------------------------------------------------------------

uint32_t attribute_size(dom::Node* n, const char* name, uint32_t fallback) {
  StringView v;
  uint64_t value;
  if (dom::get_attribute(n, name, &v) && v.trimmed().parse_uint(&value) && value > 0 && value <= CanvasBitmap::kMaxDimension) return static_cast<uint32_t>(value);
  return fallback;
}

}  // namespace

bool media_get(DomBindings::Impl& c, dom::Node* n, StringView k, Value* out) {
  Vm& vm = c.vm;
  if (n->is_tag("img")) {
    if (IS("naturalWidth") || IS("naturalHeight") || IS("complete") || IS("currentSrc") || (IS("width") && !dom::has_attribute(n, "width")) ||
        (IS("height") && !dom::has_attribute(n, "height")) || IS("x") || IS("y")) {
      PageObjects::ImageState st(vm.allocator());
      objs(vm).image_state(n, &st);
      if (IS("naturalWidth") || IS("width")) *out = num_value(st.width);
      else if (IS("naturalHeight") || IS("height")) *out = num_value(st.height);
      else if (IS("complete")) *out = bool_value(st.known ? st.complete : !(dom::has_attribute(n, "src") || dom::has_attribute(n, "srcset")));
      else if (IS("currentSrc")) *out = str_value(vm, st.current_source.view());
      else *out = num_value(0);
      return true;
    }
    return false;
  }
  if (n->is_tag("video") || n->is_tag("audio")) {
    if (IS("loop") || IS("autoplay") || IS("controls") || IS("defaultMuted") || IS("playsInline") || IS("disablePictureInPicture")) {
      const char* attribute = IS("defaultMuted") ? "muted" : IS("playsInline") ? "playsinline" : IS("disablePictureInPicture") ? "disablepictureinpicture" : IS("loop") ? "loop" : IS("autoplay") ? "autoplay" : "controls";
      *out = bool_value(dom::has_attribute(n, attribute));
      return true;
    }
    PageObjects::VideoState st;
    objs(vm).video_state(n->serial, &st);
    if (IS("currentTime")) { *out = num_value(st.current_time); return true; }
    if (IS("duration")) { *out = num_value(st.ready && st.duration >= 0 ? st.duration : nan_value()); return true; }
    if (IS("paused")) { *out = bool_value(st.paused); return true; }
    if (IS("ended")) { *out = bool_value(st.ended); return true; }
    if (IS("seeking")) { *out = bool_value(st.seeking); return true; }
    if (IS("volume")) { *out = num_value(st.volume); return true; }
    if (IS("muted")) { *out = bool_value(st.muted); return true; }
    if (IS("readyState")) { *out = num_value(st.ready_state); return true; }
    if (IS("networkState")) { *out = num_value(st.network_state); return true; }
    if (IS("videoWidth")) { *out = num_value(st.width); return true; }
    if (IS("videoHeight")) { *out = num_value(st.height); return true; }
    if (IS("playbackRate")) { *out = num_value(st.rate); return true; }
    if (IS("defaultPlaybackRate")) { *out = num_value(st.default_rate); return true; }
    if (IS("error")) { *out = st.error_code ? make_media_error(c, st.error_code) : Value::make_null(); return true; }
    if (IS("srcObject")) {   // kept by the script side (the stream of a WebRTC connection, played through the machine's speaker)
      Value get;
      *out = Value::make_null();
      if (!c.vm.get_named(Value::make_object(c.vm.global()), "__srcobject_get", &get) || !Vm::is_callable(get)) return true;
      const Value call_args[1] = {node_value(c, n)};
      if (!c.vm.call(get, Value(), call_args, 1, out)) {
        String ignored(c.vm.allocator());
        c.vm.take_exception(&ignored);
        *out = Value::make_null();
      }
      return true;
    }
    if (IS("preload")) {
      StringView p;
      const bool given = dom::get_attribute(n, "preload", &p);
      p = p.trimmed();
      *out = str_value(vm, !given ? "metadata" : p.equals_ignore_case("none") ? "none" : p.equals_ignore_case("metadata") ? "metadata" : "auto");
      return true;
    }
    if (IS("preservesPitch")) { *out = bool_value(true); return true; }
    if (st.dynamic && (IS("buffered") || IS("seekable"))) {
      *out = IS("buffered") ? make_time_ranges(c, st.buffered_ranges, st.buffered_count) : make_time_ranges(c, st.seekable_ranges, st.seekable_count);
      return true;
    }
    if (IS("buffered") || IS("seekable")) { *out = make_ranges(c, st.buffered_end); return true; }
    if (IS("played")) { *out = make_ranges(c, st.played_end); return true; }
    if (IS("currentSrc")) {
      StringView src;
      String abs(vm.allocator());
      if (dom::get_attribute(n, "src", &src) && resolve_reference(vm.allocator(), c.host.base_address(), src, &abs)) *out = str_value(vm, abs.view());
      else *out = str_value(vm, "");
      return true;
    }
    if (IS("textTracks")) {   // a TextTrackList: made by the page's built-in script
      Value make;
      *out = Value::make_object(vm.new_array());
      if (vm.get_named(Value::make_object(vm.global()), "__text_tracks", &make) && Vm::is_callable(make)) {
        const Value arg = node_value(c, n);
        Value list;
        if (vm.call(make, Value(), &arg, 1, &list)) {
          *out = list;
        } else {
          String ignored(vm.allocator());
          vm.take_exception(&ignored);
        }
      }
      return true;
    }
    if (IS("videoTracks") || IS("audioTracks")) { *out = Value::make_object(vm.new_array()); return true; }
    return false;
  }
  if (n->is_tag("track")) {   // kind, src, srclang, label, default, readyState and track: the page's built-in script knows
    if (!(IS("kind") || IS("src") || IS("srclang") || IS("label") || IS("default") || IS("readyState") || IS("track"))) return false;
    Value get;
    if (!vm.get_named(Value::make_object(vm.global()), "__track_get", &get) || !Vm::is_callable(get)) return false;
    const Value call_args[2] = {node_value(c, n), str_value(vm, k)};
    if (!vm.call(get, Value(), call_args, 2, out)) {
      String ignored(vm.allocator());
      vm.take_exception(&ignored);
      return false;
    }
    return true;
  }
  if (n->is_tag("canvas")) {
    if (IS("width")) { *out = num_value(attribute_size(n, "width", 300)); return true; }
    if (IS("height")) { *out = num_value(attribute_size(n, "height", 150)); return true; }
    return false;
  }
  return false;
}

HostClass::Set media_set(DomBindings::Impl& c, dom::Node* n, StringView k, const Value& value) {
  Vm& vm = c.vm;
  if (n->is_tag("track")) {
    if (!(IS("kind") || IS("src") || IS("srclang") || IS("label") || IS("default"))) return HostClass::Set::NotHandled;
    Value set;
    if (!vm.get_named(Value::make_object(vm.global()), "__track_set", &set) || !Vm::is_callable(set)) return HostClass::Set::NotHandled;
    const Value call_args[3] = {node_value(c, n), str_value(vm, k), value};
    Value ignored;
    return vm.call(set, Value(), call_args, 3, &ignored) ? HostClass::Set::Handled : HostClass::Set::Threw;
  }
  if ((n->is_tag("video") || n->is_tag("audio")) && IS("srcObject")) {
    Value set;
    if (!vm.get_named(Value::make_object(vm.global()), "__srcobject_set", &set) || !Vm::is_callable(set)) return HostClass::Set::Handled;
    const Value call_args[2] = {node_value(c, n), value};
    Value ignored;
    return vm.call(set, Value(), call_args, 2, &ignored) ? HostClass::Set::Handled : HostClass::Set::Threw;
  }
  if (n->is_tag("video") || n->is_tag("audio")) {
    if (IS("currentTime")) {
      double d;
      if (!vm.to_number(value, &d)) [[unlikely]] return HostClass::Set::Threw;
      if (!finite(d)) [[unlikely]] {
        vm.throw_error(ErrorKind::TypeError, "Failed to set the 'currentTime' property on 'HTMLMediaElement': The provided double value is non-finite.");
        return HostClass::Set::Threw;
      }
      objs(vm).video_seek(n->serial, d);
      return HostClass::Set::Handled;
    }
    if (IS("playbackRate") || IS("defaultPlaybackRate")) {
      double d;
      if (!vm.to_number(value, &d)) [[unlikely]] return HostClass::Set::Threw;
      if (!finite(d)) [[unlikely]] {
        vm.throw_error(ErrorKind::TypeError, "The provided double value is non-finite.");
        return HostClass::Set::Threw;
      }
      if (d < 0 || d > 16 || (d > 0 && d < 0.0625)) [[unlikely]] {   // (what the player can be made to do: 1/16 to 16 times the speed, or stopped)
        throw_dom(vm, "NotSupportedError", "The provided playback rate is not in the supported playback range.");
        return HostClass::Set::Threw;
      }
      if (IS("playbackRate")) objs(vm).video_set_rate(n->serial, d);
      else objs(vm).video_set_default_rate(n->serial, d);
      return HostClass::Set::Handled;
    }
    if (IS("preload")) {
      String text(vm.allocator());
      if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
      dom::set_attribute(n, "preload", text.view());
      return HostClass::Set::Handled;
    }
    if (IS("volume")) {
      double d;
      if (!vm.to_number(value, &d)) [[unlikely]] return HostClass::Set::Threw;
      if (!(d >= 0 && d <= 1)) [[unlikely]] {
        throw_dom(vm, "IndexSizeError", "The volume provided is outside the range [0, 1].");
        return HostClass::Set::Threw;
      }
      objs(vm).video_set_volume(n->serial, d);
      return HostClass::Set::Handled;
    }
    if (IS("muted")) {
      objs(vm).video_set_muted(n->serial, Vm::to_boolean(value));
      return HostClass::Set::Handled;
    }
    if (IS("loop") || IS("autoplay") || IS("controls") || IS("defaultMuted") || IS("playsInline")) {
      const char* attribute = IS("defaultMuted") ? "muted" : IS("playsInline") ? "playsinline" : IS("loop") ? "loop" : IS("autoplay") ? "autoplay" : "controls";
      const bool on = Vm::to_boolean(value);
      if (on) dom::set_attribute(n, attribute, "");
      else dom::remove_attribute(n, attribute);
      if (IS("loop")) objs(vm).video_set_loop(n->serial, on);
      return HostClass::Set::Handled;
    }
    if (IS("preservesPitch") || IS("currentSrc") || IS("duration") || IS("paused") || IS("ended") || IS("readyState") || IS("networkState") || IS("seeking") ||
        IS("error") || IS("buffered") || IS("seekable") || IS("played") || IS("videoWidth") || IS("videoHeight"))
      return HostClass::Set::Handled;   // (read-only)
    return HostClass::Set::NotHandled;
  }
  if (n->is_tag("canvas") && (IS("width") || IS("height"))) {
    double d;
    if (!vm.to_number(value, &d)) [[unlikely]] return HostClass::Set::Threw;
    if (!(d >= 0) || d > CanvasBitmap::kMaxDimension) d = IS("width") ? 300 : 150;
    String text(vm.allocator());
    text.append_uint(static_cast<uint64_t>(d));
    dom::set_attribute(n, IS("width") ? "width" : "height", text.view());
    // a new size is a new, blank canvas
    PageObjects& o = objs(vm);
    if (o.existing_canvas(n->serial)) o.canvas(n->serial, attribute_size(n, "width", 300), attribute_size(n, "height", 150));
    return HostClass::Set::Handled;
  }
  if (n->is_tag("img") && (IS("naturalWidth") || IS("naturalHeight") || IS("complete") || IS("currentSrc"))) return HostClass::Set::Handled;
  return HostClass::Set::NotHandled;
}

namespace {

// --- Element methods --------------------------------------------------------------------------------------------------------------

StringView attr_text(const dom::Node* n, const char* name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v.trimmed() : StringView();
}

NATIVE(el_play) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (!n->is_tag("video") && !n->is_tag("audio")) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "play is not a function");
  // The promise is settled at once: fulfilled when the element can play (or will, when its file is there), rejected when it has nothing it could play.
  JsObject* promise = vm.new_promise();
  if (!promise) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
  bool has_source = !attr_text(n, "src").empty();
  for (const dom::Node* child = n->first_child; child && !has_source; child = child->next)
    if (child->is_tag("source") && !attr_text(child, "src").empty()) has_source = true;
  if (objs(vm).video_play(n->serial, n->is_tag("audio"), has_source)) {
    vm.promise_fulfill(promise, Value());
  } else {
    throw_dom(vm, "NotSupportedError", "Failed to load because no supported source was found.");
    Value reason;
    vm.take_exception_value(&reason);
    vm.promise_reject(promise, reason);
  }
  *result = Value::make_object(promise);
  return true;
}

NATIVE(el_fast_seek) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  double d;
  if (!need_args(vm, argc, 1, "fastSeek") || !arg_number(vm, args, argc, 0, &d)) return false;
  if (!finite(d)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'fastSeek' on 'HTMLMediaElement': The provided double value is non-finite.");
  if (n->is_tag("video") || n->is_tag("audio")) objs(vm).video_seek(n->serial, d);
  return true;
}

NATIVE(el_pause) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (n->is_tag("video") || n->is_tag("audio")) objs(vm).video_pause(n->serial);
  return true;
}

NATIVE(el_load) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (n->is_tag("video") || n->is_tag("audio")) {
    objs(vm).video_load(n->serial);
    n->owner->touch();   // (the page is drawn again, which fetches it)
  }
  return true;
}

NATIVE(el_can_play_type) {
  String type(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &type)) return false;
  const StringView t = type.view();
  dom::Node* n = this_node(vm, self);
  bool maybe = t.starts_with("video/mp4") || t.starts_with("video/quicktime") || t.starts_with("video/x-msvideo") || t.starts_with("image/gif") ||
               t.starts_with("video/webm") || t.starts_with("video/x-matroska");
  if (n && n->is_tag("audio")) {
    maybe = false;
    for (const char* ok : {"audio/mpeg", "audio/mp3", "audio/mp4", "audio/x-m4a", "audio/aac", "audio/ogg", "audio/flac", "audio/wav", "audio/wave", "audio/x-wav", "audio/aiff",
                           "audio/x-aiff", "audio/basic", "audio/midi", "audio/x-midi", "audio/webm", "audio/opus", "audio/x-matroska", "video/webm"})
      if (t.starts_with(ok)) maybe = true;
  }
  // A WebM type with a codecs list is only as good as its codecs: the ones WebM carries that this machine decodes.
  if (maybe && (t.starts_with("video/webm") || t.starts_with("audio/webm") || t.starts_with("video/x-matroska") || t.starts_with("audio/x-matroska"))) {
    const uint64_t at = t.find("codecs");
    if (at != StringView::npos) {
      StringView list = t.substr(at + 6);
      uint64_t q = 0;
      while (q < list.size() && (list[q] == '=' || list[q] == ' ' || list[q] == '"' || list[q] == '\'')) ++q;
      list = list.substr(q);
      uint64_t i = 0;
      while (i < list.size() && list[i] != '"' && list[i] != '\'') {
        uint64_t j = i;
        while (j < list.size() && list[j] != ',' && list[j] != '"' && list[j] != '\'') ++j;
        const StringView codec = list.substr(i, j - i).trimmed();
        const bool known = codec.equals_ignore_case("vp8") || codec.equals_ignore_case("vp9") || codec.starts_with("vp09.") || codec.starts_with("av01.") ||
                           codec.equals_ignore_case("opus") || codec.equals_ignore_case("vorbis");
        if (!codec.empty() && !known) maybe = false;
        i = j + 1;
      }
    }
  }
  *result = str_value(vm, maybe ? (t.contains("codecs") ? "probably" : "maybe") : "");
  return true;
}

// __video_quality(video): [pictures shown, pictures dropped] so far (getVideoPlaybackQuality).
NATIVE(video_quality_native) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  uint64_t presented = 0, dropped = 0;
  if (n && n->is_element()) objs(vm).video_quality(n->serial, &presented, &dropped);
  JsObject* a = vm.new_array();
  vm.array_push(a, num_value(static_cast<double>(presented)));
  vm.array_push(a, num_value(static_cast<double>(dropped)));
  *result = Value::make_object(a);
  return true;
}

NATIVE(el_capture_stream) {
  (void)args; (void)argc; (void)result;
  dom::Node* n = node_of(self);   // (a tainted canvas is refused first, as HTML asks: what a stream of it would carry is not the page's to have)
  if (n && n->is_tag("canvas") && !objs(vm).canvas_origin_clean(n->serial)) [[unlikely]]
    return throw_dom(vm, "SecurityError", "Failed to execute 'captureStream' on 'HTMLCanvasElement': Canvas is not origin-clean.");
  return vm.throw_error(ErrorKind::TypeError, "captureStream is not supported");
}

// --- The 2D context -----------------------------------------------------------------------------------------------------------------

extern const HostClass kContextClass;

CanvasBitmap* context_bitmap(PageObjects& objects, const Value& self) {
  if (!self.is_object() || self.as_object()->host != &kContextClass) return nullptr;
  return objects.existing_canvas(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self.as_object()->host_data)));
}

// The serial of the canvas element a 2D context draws on (the context's host data; see context_bitmap).
uint32_t context_canvas(const Value& self) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self.as_object()->host_data)); }

#define CTX()                                              \
  PageObjects& objects = objs(vm);                         \
  PageObjects::Lock lock(objects);                         \
  CanvasBitmap* bm = context_bitmap(objects, self);        \
  if (!bm) return true;                                    \
  (void)bm;

#define NUM(i, name)                                        \
  double name;                                              \
  if (!arg_number(vm, args, argc, i, &name)) return false;

void format_color(uint32_t argb, String* out) {
  const uint32_t a = argb >> 24;
  static const char kHex[] = "0123456789abcdef";
  if (a == 255) {
    out->push_back('#');
    for (int shift = 20; shift >= 0; shift -= 4) out->push_back(kHex[(argb >> shift) & 15]);
    return;
  }
  out->append("rgba(");
  out->append_uint((argb >> 16) & 0xFF);
  out->append(", ");
  out->append_uint((argb >> 8) & 0xFF);
  out->append(", ");
  out->append_uint(argb & 0xFF);
  out->append(", ");
  const uint32_t m = (a * 1000 + 127) / 255;
  out->append_uint(m / 1000);
  if (m % 1000) {
    out->push_back('.');
    char digits[3] = {static_cast<char>('0' + (m / 100) % 10), static_cast<char>('0' + (m / 10) % 10), static_cast<char>('0' + m % 10)};
    uint32_t n = 3;
    while (n > 0 && digits[n - 1] == '0') --n;
    out->append(StringView(digits, n));
  }
  out->push_back(')');
}

bool parse_color(StringView text, uint32_t* out) {
  text = text.trimmed();
  if (text.equals_ignore_case("currentcolor")) {
    *out = 0xFF000000u;
    return true;
  }
  return parse_css_color_alpha(text, out);
}

// An ImageSource for an <img>, <canvas> or <video> element value (an OffscreenCanvas and an ImageBitmap are canvases too). `origin_clean`: are its pixels
// CORS-same-origin (HTML's "the image argument is not origin-clean": a picture or video of another origin without CORS, or a canvas that is tainted)?
bool source_pixels(Vm& vm, const Value& v, ImageSource* src, bool* origin_clean) {
  *origin_clean = false;
  dom::Node* n = node_of(v);
  if (!n || !n->is_element()) return false;
  PageObjects& o = objs(vm);
  if (n->is_tag("img")) return o.image_pixels(n->serial, src, origin_clean);
  if (n->is_tag("video")) return o.video_pixels(n->serial, src, origin_clean);
  if (n->is_tag("canvas")) {
    flush_gl(impl(vm), n->serial);   // (a WebGL canvas draws lazily)
    PageObjects::Lock lock(o);
    CanvasBitmap* b = o.existing_canvas(n->serial);
    if (!b) return false;
    if (!gl_cleared_pixels(impl(vm), n->serial, src)) *src = b->snapshot();   // (a WebGL drawing buffer cleared after it was composited reads as cleared)
    *origin_clean = o.canvas_origin_clean(n->serial);
    return src->valid();
  }
  return false;
}

// The SecurityError of a read of a tainted canvas.
bool throw_tainted(Vm& vm, const char* operation) {
  String m(vm.allocator());
  m.append("Failed to execute '");
  m.append(operation);
  m.append("': The canvas has been tainted by cross-origin data.");
  return throw_dom(vm, "SecurityError", m.view());
}

bool is_source_element(const Value& v) {
  dom::Node* n = node_of(v);
  return n && (n->is_tag("img") || n->is_tag("video") || n->is_tag("canvas"));
}

// Reads a fill or stroke style value into a paint. `*valid` is false when it is not one (the assignment is ignored).
bool read_style(Vm& vm, CanvasBitmap* bm, uint32_t canvas, const Value& v, CanvasPaint* paint, String* normalized, bool* valid) {
  *valid = false;
  DomBindings::Impl& c = impl(vm);
  if (v.is_object()) {
    JsObject* o = v.as_object();
    Value kind;
    if (vm.get_plain(o, key_of(vm, "__gk"), &kind)) {   // a gradient
      Value values, stops;
      if (!vm.get_plain(o, key_of(vm, "__gv"), &values) || !vm.get_plain(o, key_of(vm, "__gs"), &stops) || !values.is_object() || !stops.is_object()) return true;
      CanvasPaint p;
      p.kind = kind.u.number == 0 ? CanvasPaint::Kind::Linear : kind.u.number == 1 ? CanvasPaint::Kind::Radial : CanvasPaint::Kind::Conic;
      double nums[6] = {};
      JsObject* vals = values.as_object();
      for (uint32_t i = 0; i < vals->length && i < 6; ++i) nums[i] = vals->items[i].is_number() ? vals->items[i].u.number : 0;
      if (p.kind == CanvasPaint::Kind::Linear) {
        p.x0 = nums[0]; p.y0 = nums[1]; p.x1 = nums[2]; p.y1 = nums[3];
      } else if (p.kind == CanvasPaint::Kind::Radial) {
        p.x0 = nums[0]; p.y0 = nums[1]; p.r0 = nums[2]; p.x1 = nums[3]; p.y1 = nums[4]; p.r1 = nums[5];
      } else {
        p.r0 = nums[0]; p.x0 = nums[1]; p.y0 = nums[2];
      }
      JsObject* list = stops.as_object();
      for (uint32_t i = 0; i < list->length; ++i) {
        if (!list->items[i].is_object()) continue;
        JsObject* pair = list->items[i].as_object();
        if (pair->length >= 2) p.add_stop(pair->items[0].u.number, static_cast<uint32_t>(pair->items[1].u.number));
      }
      *paint = p;
      *valid = true;
      return true;
    }
    Value source;
    if (vm.get_plain(o, key_of(vm, "__pat"), &source)) {   // a pattern
      // (HTML: a pattern made from something that is not origin-clean taints the canvas whose fillStyle or strokeStyle it becomes. It is drawn from its
      // element as that is now, so the element's state now counts as well as the one the pattern was made with)
      Value made_clean;
      const bool pattern_clean = vm.get_plain(o, key_of(vm, "__pclean"), &made_clean) && Vm::to_boolean(made_clean);
      ImageSource src;
      bool source_clean = false;
      const bool have = source_pixels(vm, source, &src, &source_clean);
      if (!pattern_clean || (have && !source_clean)) objs(vm).taint_canvas(canvas);
      if (!have) return true;
      Value rx, ry;
      vm.get_plain(o, key_of(vm, "__rx"), &rx);
      vm.get_plain(o, key_of(vm, "__ry"), &ry);
      CanvasPaint p;
      p.kind = CanvasPaint::Kind::Pattern;
      p.pattern = bm->add_pattern(src);
      p.repeat_x = Vm::to_boolean(rx);
      p.repeat_y = Vm::to_boolean(ry);
      if (p.pattern == 0) return true;
      *paint = p;
      *valid = true;
      return true;
    }
    (void)c;
  }
  String text(vm.allocator());
  if (!arg_text(vm, v, &text)) return false;
  uint32_t color;
  if (!parse_color(text.view(), &color)) return true;
  CanvasPaint p;
  p.kind = CanvasPaint::Kind::Solid;
  p.color = color;
  *paint = p;
  normalized->clear();
  format_color(color, normalized);
  *valid = true;
  return true;
}

bool is_state_property(StringView k) {
  static const char* const kNames[] = {"fillStyle", "strokeStyle", "lineWidth", "lineCap", "lineJoin", "miterLimit", "lineDashOffset", "globalAlpha", "globalCompositeOperation",
                                       "imageSmoothingEnabled", "textAlign", "textBaseline", "direction", "shadowBlur", "shadowOffsetX", "shadowOffsetY", "shadowColor", "font"};
  for (const char* n : kNames)
    if (k.equals(n)) return true;
  return false;
}

bool ctx_get(Vm& vm, JsObject* o, JsString* key, Value* out) {
  const StringView k = key->view();
  if (!is_state_property(k)) return false;
  PageObjects& objects = objs(vm);
  PageObjects::Lock lock(objects);
  CanvasBitmap* bm = objects.existing_canvas(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(o->host_data)));
  if (!bm) return false;
  const CanvasState& s = bm->state();
  if (IS("fillStyle") || IS("strokeStyle")) {
    const CanvasPaint& paint = IS("fillStyle") ? s.fill : s.stroke;
    Value v;
    if (paint.kind != CanvasPaint::Kind::Solid && vm.get_plain(o, key_of(vm, IS("fillStyle") ? "__fs" : "__ss"), &v)) {
      *out = v;
    } else {
      String text(vm.allocator());
      format_color(paint.color, &text);
      *out = str_value(vm, text.view());
    }
    return true;
  }
  if (IS("lineWidth")) { *out = num_value(s.line_width); return true; }
  if (IS("lineCap")) { *out = str_value(vm, s.line_cap == 1 ? "round" : s.line_cap == 2 ? "square" : "butt"); return true; }
  if (IS("lineJoin")) { *out = str_value(vm, s.line_join == 1 ? "round" : s.line_join == 2 ? "bevel" : "miter"); return true; }
  if (IS("miterLimit")) { *out = num_value(s.miter_limit); return true; }
  if (IS("lineDashOffset")) { *out = num_value(s.dash_offset); return true; }
  if (IS("globalAlpha")) { *out = num_value(s.global_alpha); return true; }
  if (IS("globalCompositeOperation")) { *out = str_value(vm, composite_name(s.composite)); return true; }
  if (IS("imageSmoothingEnabled")) { *out = bool_value(s.smoothing); return true; }
  if (IS("textAlign")) {
    static const char* const kNames[] = {"start", "end", "left", "right", "center"};
    *out = str_value(vm, kNames[s.text_align < 5 ? s.text_align : 0]);
    return true;
  }
  if (IS("textBaseline")) {
    static const char* const kNames[] = {"alphabetic", "top", "hanging", "middle", "ideographic", "bottom"};
    *out = str_value(vm, kNames[s.text_baseline < 6 ? s.text_baseline : 0]);
    return true;
  }
  if (IS("direction")) { *out = str_value(vm, s.direction == 1 ? "ltr" : s.direction == 2 ? "rtl" : "inherit"); return true; }
  if (IS("shadowBlur")) { *out = num_value(s.shadow_blur); return true; }
  if (IS("shadowOffsetX")) { *out = num_value(s.shadow_x); return true; }
  if (IS("shadowOffsetY")) { *out = num_value(s.shadow_y); return true; }
  if (IS("shadowColor")) {
    String text(vm.allocator());
    format_color(s.shadow_color, &text);
    if ((s.shadow_color >> 24) == 0) text.assign("rgba(0, 0, 0, 0)");
    *out = str_value(vm, text.view());
    return true;
  }
  if (IS("font")) {
    *out = s.font_text_length ? str_value(vm, StringView(s.font_text, s.font_text_length)) : str_value(vm, "10px sans-serif");
    return true;
  }
  return false;
}

HostClass::Set ctx_set(Vm& vm, JsObject* o, JsString* key, const Value& value) {
  const StringView k = key->view();
  if (!is_state_property(k) && !k.equals("canvas")) return HostClass::Set::NotHandled;
  PageObjects& objects = objs(vm);
  PageObjects::Lock lock(objects);
  CanvasBitmap* bm = objects.existing_canvas(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(o->host_data)));
  if (!bm) return HostClass::Set::NotHandled;
  CanvasState& s = bm->state();
  double d = 0;
  String text(vm.allocator());
  auto number = [&](double* into, bool (*ok)(double)) {
    if (!vm.to_number(value, &d)) [[unlikely]] return HostClass::Set::Threw;
    if (finite(d) && ok(d)) *into = d;
    return HostClass::Set::Handled;
  };
  if (IS("fillStyle") || IS("strokeStyle")) {
    CanvasPaint p;
    bool valid;
    String normalized(vm.allocator());
    if (!read_style(vm, bm, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(o->host_data)), value, &p, &normalized, &valid)) [[unlikely]] return HostClass::Set::Threw;
    if (valid) {
      (IS("fillStyle") ? s.fill : s.stroke) = p;
      if (p.kind != CanvasPaint::Kind::Solid) vm.define(o, key_of(vm, IS("fillStyle") ? "__fs" : "__ss"), value, 0);
    }
    return HostClass::Set::Handled;
  }
  if (IS("lineWidth")) return number(&s.line_width, [](double v) { return v > 0; });
  if (IS("miterLimit")) return number(&s.miter_limit, [](double v) { return v > 0; });
  if (IS("lineDashOffset")) return number(&s.dash_offset, [](double) { return true; });
  if (IS("globalAlpha")) return number(&s.global_alpha, [](double v) { return v >= 0 && v <= 1; });
  if (IS("shadowBlur")) return number(&s.shadow_blur, [](double v) { return v >= 0; });
  if (IS("shadowOffsetX")) return number(&s.shadow_x, [](double) { return true; });
  if (IS("shadowOffsetY")) return number(&s.shadow_y, [](double) { return true; });
  if (IS("lineCap") || IS("lineJoin") || IS("globalCompositeOperation") || IS("textAlign") || IS("textBaseline") || IS("direction") || IS("shadowColor") || IS("font")) {
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    const StringView t = text.view();
    if (IS("lineCap")) {
      if (t.equals("butt")) s.line_cap = 0;
      else if (t.equals("round")) s.line_cap = 1;
      else if (t.equals("square")) s.line_cap = 2;
    } else if (IS("lineJoin")) {
      if (t.equals("miter")) s.line_join = 0;
      else if (t.equals("round")) s.line_join = 1;
      else if (t.equals("bevel")) s.line_join = 2;
    } else if (IS("globalCompositeOperation")) {
      Composite op;
      if (parse_composite(t, &op)) s.composite = op;
    } else if (IS("textAlign")) {
      static const char* const kNames[] = {"start", "end", "left", "right", "center"};
      for (uint8_t i = 0; i < 5; ++i)
        if (t.equals(kNames[i])) s.text_align = i;
    } else if (IS("textBaseline")) {
      static const char* const kNames[] = {"alphabetic", "top", "hanging", "middle", "ideographic", "bottom"};
      for (uint8_t i = 0; i < 6; ++i)
        if (t.equals(kNames[i])) s.text_baseline = i;
    } else if (IS("direction")) {
      static const char* const kNames[] = {"inherit", "ltr", "rtl"};
      for (uint8_t i = 0; i < 3; ++i)
        if (t.equals(kNames[i])) s.direction = i;
    } else if (IS("shadowColor")) {
      uint32_t color;
      if (parse_color(t, &color)) s.shadow_color = color;
    } else {   // font: "italic bold 16px/20px Arial, sans-serif"
      CanvasFontSpec spec;
      if (parse_canvas_font(t, 16, &spec) && spec.size > 0) {
        s.font_size = spec.size;
        s.font_bold = spec.weight >= 600;
        const uint64_t n = t.size() < sizeof s.font_text ? t.size() : sizeof s.font_text;
        for (uint64_t k = 0; k < n; ++k) s.font_text[k] = t[k];
        s.font_text_length = static_cast<uint8_t>(n);
      }
    }
    return HostClass::Set::Handled;
  }
  if (IS("imageSmoothingEnabled")) {
    s.smoothing = Vm::to_boolean(value);
    return HostClass::Set::Handled;
  }
  if (IS("canvas")) return HostClass::Set::Handled;
  return HostClass::Set::NotHandled;
}

const HostClass kContextClass = {"CanvasRenderingContext2D", ctx_get, ctx_set, nullptr, nullptr, true};

// --- State and transforms

NATIVE(ctx_save) { CTX(); bm->save(); return true; }
NATIVE(ctx_restore) { CTX(); bm->restore(); return true; }
NATIVE(ctx_reset) { CTX(); bm->reset(); objects.mark_dirty(); return true; }
NATIVE(ctx_is_lost) { (void)self; (void)args; (void)argc; *result = bool_value(false); (void)vm; return true; }

NATIVE(ctx_scale) {
  CTX();
  if (!need_args(vm, argc, 2, "scale")) return false;
  NUM(0, x); NUM(1, y);
  if (finite(x) && finite(y)) bm->transform_by(make_transform(x, 0, 0, y, 0, 0));
  return true;
}
NATIVE(ctx_translate) {
  CTX();
  if (!need_args(vm, argc, 2, "translate")) return false;
  NUM(0, x); NUM(1, y);
  if (finite(x) && finite(y)) bm->transform_by(make_transform(1, 0, 0, 1, x, y));
  return true;
}
NATIVE(ctx_rotate) {
  CTX();
  if (!need_args(vm, argc, 1, "rotate")) return false;
  NUM(0, a);
  if (finite(a)) {
    const double cs = fmath::cos(a), sn = fmath::sin(a);
    bm->transform_by(make_transform(cs, sn, -sn, cs, 0, 0));
  }
  return true;
}
NATIVE(ctx_transform) {
  CTX();
  if (!need_args(vm, argc, 6, "transform")) return false;
  NUM(0, a); NUM(1, b); NUM(2, cc); NUM(3, d); NUM(4, e); NUM(5, f);
  if (finite(a) && finite(b) && finite(cc) && finite(d) && finite(e) && finite(f)) bm->transform_by(make_transform(a, b, cc, d, e, f));
  return true;
}

bool read_matrix(Vm& vm, const Value* args, uint32_t argc, Transform* m) {
  if (argc >= 6) {
    double v[6];
    for (int i = 0; i < 6; ++i)
      if (!vm.to_number(args[i], &v[i])) return false;
    *m = make_transform(v[0], v[1], v[2], v[3], v[4], v[5]);
    return true;
  }
  if (argc >= 1 && args[0].is_object()) {
    double v[6];
    static const char* const kNames[] = {"a", "b", "c", "d", "e", "f"};
    for (int i = 0; i < 6; ++i) {
      Value item;
      if (!vm.get_named(args[0], kNames[i], &item) || !vm.to_number(item, &v[i])) return false;
    }
    *m = make_transform(v[0], v[1], v[2], v[3], v[4], v[5]);
    return true;
  }
  *m = Transform::Identity();
  return true;
}

NATIVE(ctx_set_transform) {
  CTX();
  Transform m = Transform::Identity();
  if (!read_matrix(vm, args, argc, &m)) return false;
  bm->set_transform(m);
  return true;
}
NATIVE(ctx_reset_transform) { CTX(); bm->set_transform(Transform::Identity()); return true; }
NATIVE(ctx_get_transform) {
  CTX();
  const Transform& m = bm->state().ctm;
  JsObject* o = vm.new_plain();
  const double v[6] = {tr_a(m), tr_b(m), tr_c(m), tr_d(m), tr_e(m), tr_f(m)};
  static const char* const kNames[] = {"a", "b", "c", "d", "e", "f"};
  static const char* const kAlt[] = {"m11", "m12", "m21", "m22", "m41", "m42"};
  for (int i = 0; i < 6; ++i) {
    vm.define_named(o, kNames[i], num_value(v[i]));
    vm.define_named(o, kAlt[i], num_value(v[i]));
  }
  vm.define_named(o, "is2D", bool_value(true));
  vm.define_named(o, "isIdentity", bool_value(tr_a(m) == 1 && tr_b(m) == 0 && tr_c(m) == 0 && tr_d(m) == 1 && tr_e(m) == 0 && tr_f(m) == 0));
  *result = Value::make_object(o);
  return true;
}

// --- Gradients and patterns

bool make_gradient(Vm& vm, int kind, std::initializer_list<double> values, Value* result) {
  DomBindings::Impl& c = impl(vm);
  JsObject* g = vm.new_object(c.gradient_proto);
  JsObject* vals = vm.new_array();
  for (double v : values) vm.array_push(vals, num_value(v));
  vm.define(g, key_of(vm, "__gk"), num_value(kind), 0);
  vm.define(g, key_of(vm, "__gv"), Value::make_object(vals), 0);
  vm.define(g, key_of(vm, "__gs"), Value::make_object(vm.new_array()), 0);
  *result = Value::make_object(g);
  return true;
}

NATIVE(ctx_create_linear_gradient) {
  (void)self;
  if (!need_args(vm, argc, 4, "createLinearGradient")) return false;
  double v[4];
  for (int i = 0; i < 4; ++i) {
    if (!arg_number(vm, args, argc, static_cast<uint32_t>(i), &v[i])) return false;
    if (!finite(v[i])) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The provided double value is non-finite.");
  }
  return make_gradient(vm, 0, {v[0], v[1], v[2], v[3]}, result);
}

NATIVE(ctx_create_radial_gradient) {
  (void)self;
  if (!need_args(vm, argc, 6, "createRadialGradient")) return false;
  double v[6];
  for (int i = 0; i < 6; ++i) {
    if (!arg_number(vm, args, argc, static_cast<uint32_t>(i), &v[i])) return false;
    if (!finite(v[i])) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The provided double value is non-finite.");
  }
  if (v[2] < 0 || v[5] < 0) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The radius provided is negative.");
  return make_gradient(vm, 1, {v[0], v[1], v[2], v[3], v[4], v[5]}, result);
}

NATIVE(ctx_create_conic_gradient) {
  (void)self;
  if (!need_args(vm, argc, 3, "createConicGradient")) return false;
  double v[3];
  for (int i = 0; i < 3; ++i) {
    if (!arg_number(vm, args, argc, static_cast<uint32_t>(i), &v[i])) return false;
    if (!finite(v[i])) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The provided double value is non-finite.");
  }
  return make_gradient(vm, 2, {v[0], v[1], v[2]}, result);
}

NATIVE(gradient_add_color_stop) {
  if (!need_args(vm, argc, 2, "addColorStop")) return false;
  NUM(0, offset);
  if (!(offset >= 0 && offset <= 1)) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The provided value is outside the range (0.0, 1.0).");
  String text(vm.allocator());
  if (!arg_text(vm, args[1], &text)) return false;
  uint32_t color;
  if (!parse_color(text.view(), &color)) [[unlikely]] return throw_dom(vm, "SyntaxError", "The value provided could not be parsed as a color.");
  Value stops;
  if (!self.is_object() || !vm.get_plain(self.as_object(), key_of(vm, "__gs"), &stops) || !stops.is_object()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  JsObject* pair = vm.new_array();
  vm.array_push(pair, num_value(offset));
  vm.array_push(pair, num_value(color));
  vm.array_push(stops.as_object(), Value::make_object(pair));
  return true;
}

NATIVE(ctx_create_pattern) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  if (!need_args(vm, argc, 1, "createPattern")) return false;
  if (!is_source_element(args[0])) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The provided value is not of type '(CSSImageValue or HTMLImageElement or HTMLVideoElement or HTMLCanvasElement or ImageBitmap)'");
  String rep(vm.allocator());
  if (argc > 1 && !args[1].is_nullish() && !arg_text(vm, args[1], &rep)) return false;
  bool rx = true, ry = true;
  if (rep.empty() || rep.view().equals("repeat")) {
  } else if (rep.view().equals("repeat-x")) {
    ry = false;
  } else if (rep.view().equals("repeat-y")) {
    rx = false;
  } else if (rep.view().equals("no-repeat")) {
    rx = ry = false;
  } else {
    return throw_dom(vm, "SyntaxError", "The repetition mode is not valid.");
  }
  // (its origin-clean flag is that of the picture as it is now; one not loaded yet has no pixels of anybody)
  ImageSource now;
  bool clean = false;
  const bool loaded = source_pixels(vm, args[0], &now, &clean);
  JsObject* p = vm.new_object(c.pattern_proto);
  vm.define(p, key_of(vm, "__pat"), args[0], 0);
  vm.define(p, key_of(vm, "__pclean"), bool_value(!loaded || clean), 0);
  vm.define(p, key_of(vm, "__rx"), bool_value(rx), 0);
  vm.define(p, key_of(vm, "__ry"), bool_value(ry), 0);
  *result = Value::make_object(p);
  return true;
}

// --- Paths --------------------------------------------------------------------------------------------------------------------------
//
// A Path2D keeps what was drawn into it as a list of operations in a property scripts do not see, [[code, numbers...], ...]; drawing with one builds a
// Path from the list.

enum PathOp : int { kOpMove, kOpLine, kOpBezier, kOpQuad, kOpArc, kOpArcTo, kOpEllipse, kOpRect, kOpClose, kOpRoundRect, kOpAdd };

bool is_path2d(Vm& vm, const Value& v) {
  Value ops;
  return v.is_object() && vm.get_plain(v.as_object(), key_of(vm, "__ops"), &ops) && ops.is_object();
}

bool op_numbers(Vm& vm, const Value* args, uint32_t argc, uint32_t n, JsObject* op) {
  for (uint32_t i = 0; i < n; ++i) {
    double d;
    if (!arg_number(vm, args, argc, i, &d)) return false;
    vm.array_push(op, num_value(d));
  }
  return true;
}

// Runs the operations of a Path2D on `path` (an add_path of another Path2D is expanded).
bool build_path(Vm& vm, const Value& path2d, Path* path, uint32_t depth = 0) {
  Value ops;
  if (depth > 8 || !vm.get_plain(path2d.as_object(), key_of(vm, "__ops"), &ops) || !ops.is_object()) return true;
  JsObject* list = ops.as_object();
  for (uint32_t i = 0; i < list->length; ++i) {
    if (!list->items[i].is_object()) continue;
    JsObject* op = list->items[i].as_object();
    if (op->length == 0) continue;
    double v[10] = {};
    for (uint32_t k = 1; k < op->length && k <= 10; ++k) v[k - 1] = op->items[k].is_number() ? op->items[k].u.number : 0;
    switch (static_cast<int>(op->items[0].u.number)) {
      case kOpMove: path->move_to(v[0], v[1]); break;
      case kOpLine: path->line_to(v[0], v[1]); break;
      case kOpBezier: path->bezier_to(v[0], v[1], v[2], v[3], v[4], v[5]); break;
      case kOpQuad: path->quad_to(v[0], v[1], v[2], v[3]); break;
      case kOpArc: path->arc(v[0], v[1], v[2], v[3], v[4], v[5] != 0); break;
      case kOpArcTo: path->arc_to(v[0], v[1], v[2], v[3], v[4]); break;
      case kOpEllipse: path->ellipse(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7] != 0); break;
      case kOpRect: path->rect(v[0], v[1], v[2], v[3]); break;
      case kOpRoundRect: path->round_rect(v[0], v[1], v[2], v[3], v[4]); break;
      case kOpClose: path->close(); break;
      case kOpAdd: {   // [kOpAdd, a, b, c, d, e, f, <path2d at the end>]
        const Value inner = op->length > 7 ? op->items[7] : Value();
        if (is_path2d(vm, inner)) {
          Path sub(vm.allocator());
          if (!build_path(vm, inner, &sub, depth + 1)) return false;
          path->add_path(sub, make_transform(v[0], v[1], v[2], v[3], v[4], v[5]));
        }
        break;
      }
      default: break;
    }
  }
  return true;
}

bool path2d_add(Vm& vm, const Value& self, int code, uint32_t numbers, const Value* args, uint32_t argc, const char* name) {
  if (!need_args(vm, argc, numbers, name)) return false;
  Value ops;
  if (!self.is_object() || !vm.get_plain(self.as_object(), key_of(vm, "__ops"), &ops) || !ops.is_object()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  JsObject* op = vm.new_array();
  vm.array_push(op, num_value(code));
  if (!op_numbers(vm, args, argc, numbers, op)) return false;
  vm.array_push(ops.as_object(), Value::make_object(op));
  return true;
}

NATIVE(path_move_to) { (void)result; return path2d_add(vm, self, kOpMove, 2, args, argc, "moveTo"); }
NATIVE(path_line_to) { (void)result; return path2d_add(vm, self, kOpLine, 2, args, argc, "lineTo"); }
NATIVE(path_bezier) { (void)result; return path2d_add(vm, self, kOpBezier, 6, args, argc, "bezierCurveTo"); }
NATIVE(path_quad) { (void)result; return path2d_add(vm, self, kOpQuad, 4, args, argc, "quadraticCurveTo"); }
NATIVE(path_arc_to) { (void)result; return path2d_add(vm, self, kOpArcTo, 5, args, argc, "arcTo"); }
NATIVE(path_rect) { (void)result; return path2d_add(vm, self, kOpRect, 4, args, argc, "rect"); }
NATIVE(path_close) { (void)result; return path2d_add(vm, self, kOpClose, 0, args, argc, "closePath"); }

double radius_of(Vm& vm, const Value& v, bool* ok) {
  *ok = true;
  Value first = v;
  if (v.is_object() && v.as_object()->okind == ObjKind::Array) first = v.as_object()->length > 0 ? v.as_object()->items[0] : Value();
  double d = 0;
  if (!vm.to_number(first, &d)) *ok = false;
  return d;
}

NATIVE(path_round_rect) {
  (void)result;
  if (!need_args(vm, argc, 4, "roundRect")) return false;
  Value ops;
  if (!self.is_object() || !vm.get_plain(self.as_object(), key_of(vm, "__ops"), &ops)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  JsObject* op = vm.new_array();
  vm.array_push(op, num_value(kOpRoundRect));
  if (!op_numbers(vm, args, argc, 4, op)) return false;
  bool ok = true;
  const double r = argc > 4 ? radius_of(vm, args[4], &ok) : 0;
  if (!ok) return false;
  vm.array_push(op, num_value(r));
  vm.array_push(ops.as_object(), Value::make_object(op));
  return true;
}

NATIVE(path_arc) {
  (void)result;
  if (!need_args(vm, argc, 5, "arc")) return false;
  Value ops;
  if (!self.is_object() || !vm.get_plain(self.as_object(), key_of(vm, "__ops"), &ops)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  JsObject* op = vm.new_array();
  vm.array_push(op, num_value(kOpArc));
  if (!op_numbers(vm, args, argc, 5, op)) return false;
  vm.array_push(op, num_value(argc > 5 && Vm::to_boolean(args[5]) ? 1 : 0));
  if (args[2].is_number() && args[2].u.number < 0) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The radius provided is negative.");
  vm.array_push(ops.as_object(), Value::make_object(op));
  return true;
}

NATIVE(path_ellipse) {
  (void)result;
  if (!need_args(vm, argc, 7, "ellipse")) return false;
  Value ops;
  if (!self.is_object() || !vm.get_plain(self.as_object(), key_of(vm, "__ops"), &ops)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  JsObject* op = vm.new_array();
  vm.array_push(op, num_value(kOpEllipse));
  if (!op_numbers(vm, args, argc, 7, op)) return false;
  vm.array_push(op, num_value(argc > 7 && Vm::to_boolean(args[7]) ? 1 : 0));
  vm.array_push(ops.as_object(), Value::make_object(op));
  return true;
}

NATIVE(path_add_path) {
  (void)result;
  if (!need_args(vm, argc, 1, "addPath") || !is_path2d(vm, args[0])) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "parameter 1 is not of type 'Path2D'.");
  Value ops;
  if (!self.is_object() || !vm.get_plain(self.as_object(), key_of(vm, "__ops"), &ops)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  Transform m = Transform::Identity();
  if (argc > 1 && !read_matrix(vm, args + 1, argc - 1, &m)) return false;
  JsObject* op = vm.new_array();
  vm.array_push(op, num_value(kOpAdd));
  const double v[6] = {tr_a(m), tr_b(m), tr_c(m), tr_d(m), tr_e(m), tr_f(m)};
  for (double d : v) vm.array_push(op, num_value(d));
  vm.array_push(op, args[0]);
  vm.array_push(ops.as_object(), Value::make_object(op));
  return true;
}

// --- SVG path data ("M 10 10 L 20 20 C ... Z") for new Path2D(string)

struct SvgReader {
  StringView s;
  uint64_t i = 0;
  void skip() {
    while (i < s.size() && (s[i] == ' ' || s[i] == ',' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
  }
  bool number(double* out) {
    skip();
    const uint64_t start = i;
    if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
    double whole = 0;
    bool any = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') { whole = whole * 10 + (s[i++] - '0'); any = true; }
    if (i < s.size() && s[i] == '.') {
      ++i;
      double scale = 0.1;
      while (i < s.size() && s[i] >= '0' && s[i] <= '9') { whole += (s[i++] - '0') * scale; scale /= 10; any = true; }
    }
    if (!any) {
      i = start;
      return false;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
      uint64_t j = i + 1;
      bool neg = false;
      if (j < s.size() && (s[j] == '-' || s[j] == '+')) neg = s[j++] == '-';
      int e = 0;
      bool digits = false;
      while (j < s.size() && s[j] >= '0' && s[j] <= '9' && e < 400) { e = e * 10 + (s[j++] - '0'); digits = true; }
      if (digits) {
        i = j;
        double f = 1;
        for (int k = 0; k < e; ++k) f *= 10;
        whole = neg ? whole / f : whole * f;
      }
    }
    *out = (s[start] == '-') ? -whole : whole;
    return true;
  }
  bool flag(double* out) {
    skip();
    if (i < s.size() && (s[i] == '0' || s[i] == '1')) {
      *out = s[i++] - '0';
      return true;
    }
    return false;
  }
};

void svg_op(Vm& vm, JsObject* ops, int code, ArrayView<const double> v) {
  JsObject* op = vm.new_array();
  vm.array_push(op, num_value(code));
  for (uint64_t i = 0; i < v.size(); ++i) vm.array_push(op, num_value(v[i]));
  vm.array_push(ops, Value::make_object(op));
}

// An SVG arc from (x0,y0) to (x1,y1) as an ellipse operation.
void svg_arc(Vm& vm, JsObject* ops, double x0, double y0, double rx, double ry, double phi_deg, double large, double sweep, double x1, double y1) {
  if (rx < 0) rx = -rx;
  if (ry < 0) ry = -ry;
  if (rx == 0 || ry == 0 || (x0 == x1 && y0 == y1)) {
    const double p[2] = {x1, y1};
    svg_op(vm, ops, kOpLine, ArrayView<const double>(p, 2));
    return;
  }
  const double phi = phi_deg * kPi / 180;
  const double cp = fmath::cos(phi), sp = fmath::sin(phi);
  const double dx = (x0 - x1) / 2, dy = (y0 - y1) / 2;
  const double x1p = cp * dx + sp * dy, y1p = -sp * dx + cp * dy;
  double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
  if (lambda > 1) {
    const double s = fmath::sqrt(lambda);
    rx *= s;
    ry *= s;
  }
  const double num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
  const double den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
  double coef = den == 0 ? 0 : fmath::sqrt(num / den > 0 ? num / den : 0);
  if ((large != 0) == (sweep != 0)) coef = -coef;
  const double cxp = coef * rx * y1p / ry, cyp = -coef * ry * x1p / rx;
  const double cx = cp * cxp - sp * cyp + (x0 + x1) / 2, cy = sp * cxp + cp * cyp + (y0 + y1) / 2;
  const double ux = (x1p - cxp) / rx, uy = (y1p - cyp) / ry, vx = (-x1p - cxp) / rx, vy = (-y1p - cyp) / ry;
  const double theta = canvas_atan2(uy, ux);
  double delta = canvas_atan2(ux * vy - uy * vx, ux * vx + uy * vy);
  if (sweep == 0 && delta > 0) delta -= 2 * kPi;
  if (sweep != 0 && delta < 0) delta += 2 * kPi;
  const double e[8] = {cx, cy, rx, ry, phi, theta, theta + delta, delta < 0 ? 1.0 : 0.0};
  svg_op(vm, ops, kOpEllipse, ArrayView<const double>(e, 8));
}

void parse_svg_path(Vm& vm, StringView data, JsObject* ops) {
  SvgReader r{data};
  double cx = 0, cy = 0, sx = 0, sy = 0, last_cx = 0, last_cy = 0;   // current point, subpath start, last control point
  char command = 0, previous = 0;
  uint32_t guard = 0;
  while (guard++ < 100000) {
    r.skip();
    if (r.i >= data.size()) break;
    const char ch = data[r.i];
    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
      command = ch;
      ++r.i;
      if (command == 'Z' || command == 'z') {
        svg_op(vm, ops, kOpClose, ArrayView<const double>());
        cx = sx;
        cy = sy;
        previous = 'z';
        continue;
      }
    } else if (command == 0 || command == 'Z' || command == 'z') {
      break;
    }
    const bool rel = command >= 'a';
    const char up = static_cast<char>(rel ? command - 32 : command);
    double v[7] = {};
    auto read = [&](uint32_t n) {
      for (uint32_t k = 0; k < n; ++k)
        if (!r.number(&v[k])) return false;
      return true;
    };
    switch (up) {
      case 'M': {
        if (!read(2)) return;
        if (rel) { v[0] += cx; v[1] += cy; }
        svg_op(vm, ops, kOpMove, ArrayView<const double>(v, 2));
        cx = sx = v[0]; cy = sy = v[1];
        command = rel ? 'l' : 'L';
        break;
      }
      case 'L': {
        if (!read(2)) return;
        if (rel) { v[0] += cx; v[1] += cy; }
        svg_op(vm, ops, kOpLine, ArrayView<const double>(v, 2));
        cx = v[0]; cy = v[1];
        break;
      }
      case 'H': {
        if (!read(1)) return;
        v[1] = cy;
        if (rel) v[0] += cx;
        svg_op(vm, ops, kOpLine, ArrayView<const double>(v, 2));
        cx = v[0];
        break;
      }
      case 'V': {
        if (!read(1)) return;
        v[1] = v[0] + (rel ? cy : 0);
        v[0] = cx;
        svg_op(vm, ops, kOpLine, ArrayView<const double>(v, 2));
        cy = v[1];
        break;
      }
      case 'C': {
        if (!read(6)) return;
        if (rel) for (int k = 0; k < 6; k += 2) { v[k] += cx; v[k + 1] += cy; }
        svg_op(vm, ops, kOpBezier, ArrayView<const double>(v, 6));
        last_cx = v[2]; last_cy = v[3];
        cx = v[4]; cy = v[5];
        break;
      }
      case 'S': {
        if (!read(4)) return;
        if (rel) for (int k = 0; k < 4; k += 2) { v[k] += cx; v[k + 1] += cy; }
        const bool smooth = previous == 'C' || previous == 'S';
        const double c1x = smooth ? 2 * cx - last_cx : cx, c1y = smooth ? 2 * cy - last_cy : cy;
        const double b[6] = {c1x, c1y, v[0], v[1], v[2], v[3]};
        svg_op(vm, ops, kOpBezier, ArrayView<const double>(b, 6));
        last_cx = v[0]; last_cy = v[1];
        cx = v[2]; cy = v[3];
        break;
      }
      case 'Q': {
        if (!read(4)) return;
        if (rel) for (int k = 0; k < 4; k += 2) { v[k] += cx; v[k + 1] += cy; }
        svg_op(vm, ops, kOpQuad, ArrayView<const double>(v, 4));
        last_cx = v[0]; last_cy = v[1];
        cx = v[2]; cy = v[3];
        break;
      }
      case 'T': {
        if (!read(2)) return;
        if (rel) { v[0] += cx; v[1] += cy; }
        const bool smooth = previous == 'Q' || previous == 'T';
        const double qx = smooth ? 2 * cx - last_cx : cx, qy = smooth ? 2 * cy - last_cy : cy;
        const double b[4] = {qx, qy, v[0], v[1]};
        svg_op(vm, ops, kOpQuad, ArrayView<const double>(b, 4));
        last_cx = qx; last_cy = qy;
        cx = v[0]; cy = v[1];
        break;
      }
      case 'A': {
        if (!read(3) || !r.flag(&v[3]) || !r.flag(&v[4]) || !r.number(&v[5]) || !r.number(&v[6])) return;
        if (rel) { v[5] += cx; v[6] += cy; }
        svg_arc(vm, ops, cx, cy, v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
        cx = v[5]; cy = v[6];
        break;
      }
      default: return;
    }
    previous = up;
  }
}

NATIVE(path2d_constructor) {
  DomBindings::Impl& c = impl(vm);
  (void)self;
  JsObject* o = vm.new_object(c.path2d_proto);
  JsObject* ops = vm.new_array();
  vm.define(o, key_of(vm, "__ops"), Value::make_object(ops), 0);
  const Value a = arg_at(args, argc, 0);
  if (is_path2d(vm, a)) {
    Value other;
    vm.get_plain(a.as_object(), key_of(vm, "__ops"), &other);
    for (uint32_t i = 0; i < other.as_object()->length; ++i) vm.array_push(ops, other.as_object()->items[i]);
  } else if (!a.is_nullish()) {
    String data(vm.allocator());
    if (!arg_text(vm, a, &data)) return false;
    parse_svg_path(vm, data.view(), ops);
  }
  *result = Value::make_object(o);
  return true;
}

// The Path a drawing method works on: a Path2D argument, or the context's current path.
struct PathArg {
  Path* path = nullptr;       // nullptr: the current path
  uint32_t used = 0;          // arguments taken
};

bool read_rule(Vm& vm, const Value& v, bool* even_odd) {
  String rule(vm.allocator());
  if (!arg_text(vm, v, &rule)) return false;
  if (rule.view().equals("evenodd")) *even_odd = true;
  else if (rule.view().equals("nonzero")) *even_odd = false;
  else return vm.throw_error(ErrorKind::TypeError, "The provided value is not a valid enum value of type CanvasFillRule.");
  return true;
}

NATIVE(ctx_begin_path) { CTX(); bm->begin_path(); return true; }
NATIVE(ctx_close_path) { CTX(); bm->path().close(); return true; }
NATIVE(ctx_move_to) {
  CTX();
  if (!need_args(vm, argc, 2, "moveTo")) return false;
  NUM(0, x); NUM(1, y);
  bm->path().move_to(x, y);
  return true;
}
NATIVE(ctx_line_to) {
  CTX();
  if (!need_args(vm, argc, 2, "lineTo")) return false;
  NUM(0, x); NUM(1, y);
  bm->path().line_to(x, y);
  return true;
}
NATIVE(ctx_bezier) {
  CTX();
  if (!need_args(vm, argc, 6, "bezierCurveTo")) return false;
  NUM(0, a); NUM(1, b); NUM(2, cc); NUM(3, d); NUM(4, e); NUM(5, f);
  bm->path().bezier_to(a, b, cc, d, e, f);
  return true;
}
NATIVE(ctx_quad) {
  CTX();
  if (!need_args(vm, argc, 4, "quadraticCurveTo")) return false;
  NUM(0, a); NUM(1, b); NUM(2, cc); NUM(3, d);
  bm->path().quad_to(a, b, cc, d);
  return true;
}
NATIVE(ctx_arc) {
  CTX();
  if (!need_args(vm, argc, 5, "arc")) return false;
  NUM(0, x); NUM(1, y); NUM(2, r); NUM(3, a0); NUM(4, a1);
  if (!bm->path().arc(x, y, r, a0, a1, argc > 5 && Vm::to_boolean(args[5]))) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The radius provided is negative.");
  return true;
}
NATIVE(ctx_arc_to) {
  CTX();
  if (!need_args(vm, argc, 5, "arcTo")) return false;
  NUM(0, x1); NUM(1, y1); NUM(2, x2); NUM(3, y2); NUM(4, r);
  if (!bm->path().arc_to(x1, y1, x2, y2, r)) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The radius provided is negative.");
  return true;
}
NATIVE(ctx_ellipse) {
  CTX();
  if (!need_args(vm, argc, 7, "ellipse")) return false;
  NUM(0, x); NUM(1, y); NUM(2, rx); NUM(3, ry); NUM(4, rot); NUM(5, a0); NUM(6, a1);
  if (!bm->path().ellipse(x, y, rx, ry, rot, a0, a1, argc > 7 && Vm::to_boolean(args[7]))) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The radius provided is negative.");
  return true;
}
NATIVE(ctx_rect) {
  CTX();
  if (!need_args(vm, argc, 4, "rect")) return false;
  NUM(0, x); NUM(1, y); NUM(2, w); NUM(3, h);
  bm->path().rect(x, y, w, h);
  return true;
}
NATIVE(ctx_round_rect) {
  CTX();
  if (!need_args(vm, argc, 4, "roundRect")) return false;
  NUM(0, x); NUM(1, y); NUM(2, w); NUM(3, h);
  bool ok = true;
  const double r = argc > 4 ? radius_of(vm, args[4], &ok) : 0;
  if (!ok) return false;
  if (r < 0) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Radius value must be non-negative.");
  bm->path().round_rect(x, y, w, h, r);
  return true;
}

// fill() / fill(rule) / fill(path) / fill(path, rule); the same for clip()
bool path_and_rule(Vm& vm, const Value* args, uint32_t argc, Path* storage, bool use_ctm_path, const Path** path, bool* even_odd) {
  *path = nullptr;
  *even_odd = false;
  (void)use_ctm_path;
  uint32_t i = 0;
  if (argc > 0 && is_path2d(vm, args[0])) {
    if (!build_path(vm, args[0], storage)) return false;
    *path = storage;
    i = 1;
  }
  if (argc > i && !args[i].is_undefined()) return read_rule(vm, args[i], even_odd);
  return true;
}

NATIVE(ctx_fill) {
  CTX();
  Path storage(vm.allocator());
  const Path* path;
  bool even_odd;
  if (!path_and_rule(vm, args, argc, &storage, false, &path, &even_odd)) return false;
  bm->fill_path(path, even_odd);
  objects.mark_dirty();
  return true;
}
NATIVE(ctx_stroke) {
  CTX();
  Path storage(vm.allocator());
  const Path* path = nullptr;
  if (argc > 0 && is_path2d(vm, args[0])) {
    if (!build_path(vm, args[0], &storage)) return false;
    path = &storage;
  }
  bm->stroke_path(path);
  objects.mark_dirty();
  return true;
}
NATIVE(ctx_clip) {
  CTX();
  Path storage(vm.allocator());
  const Path* path;
  bool even_odd;
  if (!path_and_rule(vm, args, argc, &storage, false, &path, &even_odd)) return false;
  bm->clip_path(path, even_odd);
  return true;
}
NATIVE(ctx_is_point_in_path) {
  CTX();
  Path storage(vm.allocator());
  const Path* path = nullptr;
  uint32_t i = 0;
  if (argc > 0 && is_path2d(vm, args[0])) {
    if (!build_path(vm, args[0], &storage)) return false;
    path = &storage;
    i = 1;
  }
  if (!need_args(vm, argc, i + 2, "isPointInPath")) return false;
  double x, y;
  if (!arg_number(vm, args, argc, i, &x) || !arg_number(vm, args, argc, i + 1, &y)) return false;
  bool even_odd = false;
  if (argc > i + 2 && !args[i + 2].is_undefined() && !read_rule(vm, args[i + 2], &even_odd)) return false;
  *result = bool_value(finite(x) && finite(y) && bm->in_path(path, x, y, even_odd));
  return true;
}
NATIVE(ctx_is_point_in_stroke) {
  CTX();
  Path storage(vm.allocator());
  const Path* path = nullptr;
  uint32_t i = 0;
  if (argc > 0 && is_path2d(vm, args[0])) {
    if (!build_path(vm, args[0], &storage)) return false;
    path = &storage;
    i = 1;
  }
  if (!need_args(vm, argc, i + 2, "isPointInStroke")) return false;
  double x, y;
  if (!arg_number(vm, args, argc, i, &x) || !arg_number(vm, args, argc, i + 1, &y)) return false;
  *result = bool_value(finite(x) && finite(y) && bm->in_stroke(path, x, y));
  return true;
}

// --- Rectangles and text

NATIVE(ctx_fill_rect) {
  CTX();
  if (!need_args(vm, argc, 4, "fillRect")) return false;
  NUM(0, x); NUM(1, y); NUM(2, w); NUM(3, h);
  bm->fill_rect(x, y, w, h);
  objects.mark_dirty();
  return true;
}
NATIVE(ctx_stroke_rect) {
  CTX();
  if (!need_args(vm, argc, 4, "strokeRect")) return false;
  NUM(0, x); NUM(1, y); NUM(2, w); NUM(3, h);
  bm->stroke_rect(x, y, w, h);
  objects.mark_dirty();
  return true;
}
NATIVE(ctx_clear_rect) {
  CTX();
  if (!need_args(vm, argc, 4, "clearRect")) return false;
  NUM(0, x); NUM(1, y); NUM(2, w); NUM(3, h);
  bm->clear_rect(x, y, w, h);
  objects.mark_dirty();
  return true;
}

// Does text drawn by the context run from right to left? With direction = "inherit" it does what the style of its canvas says (a canvas that is not in the page: left
// to right). Called without the lock of the objects: working out a style may need them.
bool runs_right_to_left(Vm& vm, PageObjects& objects, const Value& self) {
  uint8_t direction = 0;
  {
    PageObjects::Lock lock(objects);
    const CanvasBitmap* bm = context_bitmap(objects, self);
    if (!bm) return false;
    direction = bm->state().direction;
  }
  if (direction != 0) return direction == 2;
  DomBindings::Impl& c = impl(vm);
  const dom::Node* canvas = c.doc.by_serial(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self.as_object()->host_data)));
  Style s;
  return canvas && canvas->is_tag("canvas") && dom::is_connected(canvas) && c.host.computed_style(canvas, &s) && s.direction == Direction::Rtl;
}

bool text_call(Vm& vm, const Value& self, const Value* args, uint32_t argc, bool stroke, const char* name) {
  PageObjects& objects = objs(vm);
  const bool rtl = runs_right_to_left(vm, objects, self);
  PageObjects::Lock lock(objects);
  CanvasBitmap* bm = context_bitmap(objects, self);
  if (!bm) return true;
  if (!need_args(vm, argc, 3, name)) return false;
  String text(vm.allocator());
  if (!arg_text(vm, args[0], &text)) return false;
  NUM(1, x); NUM(2, y);
  double max_width = 1e300;
  if (argc > 3 && !args[3].is_undefined() && !vm.to_number(args[3], &max_width)) return false;
  if (!finite(x) || !finite(y)) return true;
  CanvasFont font;
  if (objects.canvas_font(bm->state(), text, &font)) (void)draw_canvas_text(*bm, vm.allocator(), font, text, x, y, max_width, stroke, rtl);
  else if (stroke) bm->stroke_text(text.view(), x, y, max_width);
  else bm->fill_text(text.view(), x, y, max_width);
  objects.mark_dirty();
  return true;
}
NATIVE(ctx_fill_text) { (void)result; return text_call(vm, self, args, argc, false, "fillText"); }
NATIVE(ctx_stroke_text) { (void)result; return text_call(vm, self, args, argc, true, "strokeText"); }

NATIVE(ctx_measure_text) {
  const bool rtl = runs_right_to_left(vm, objs(vm), self);
  CTX();
  String text(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  const double size = bm->state().font_size;
  CanvasTextMetrics t;
  CanvasFont font;
  if (!objects.canvas_font(bm->state(), text, &font) || !measure_canvas_text(vm.allocator(), font, text, bm->state().text_align, bm->state().text_baseline, &t, rtl)) {
    t.width = t.right = bm->measure_text(text.view());
    t.ascent = t.font_ascent = size * 0.75, t.descent = t.font_descent = size * 0.25;
  }
  const struct {
    const char* name;
    double value;
  } values[] = {{"width", t.width}, {"actualBoundingBoxLeft", t.left}, {"actualBoundingBoxRight", t.right}, {"actualBoundingBoxAscent", t.ascent},
                {"actualBoundingBoxDescent", t.descent}, {"fontBoundingBoxAscent", t.font_ascent}, {"fontBoundingBoxDescent", t.font_descent}, {"emHeightAscent", t.font_ascent},
                {"emHeightDescent", t.font_descent}};
  JsObject* m = vm.new_object(impl(vm).text_metrics_proto);
  for (const auto& v : values) vm.define_named(m, v.name, num_value(v.value));
  vm.define_named(m, "alphabeticBaseline", num_value(0));
  *result = Value::make_object(m);
  return true;
}

NATIVE(ctx_set_line_dash) {
  CTX();
  if (!need_args(vm, argc, 1, "setLineDash")) return false;
  CanvasState& s = bm->state();
  if (!args[0].is_object()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The provided value cannot be converted to a sequence.");
  Value len;
  if (!vm.get(args[0], vm.length_name(), &len)) return false;
  double n;
  if (!vm.to_number(len, &n)) return false;
  double values[CanvasState::kMaxDashes];
  uint32_t count = 0;
  for (uint32_t i = 0; i < static_cast<uint32_t>(n) && i < CanvasState::kMaxDashes; ++i) {
    Value item;
    double d;
    if (!vm.get_member(args[0], num_value(i), &item) || !vm.to_number(item, &d)) return false;
    if (!finite(d) || d < 0) return true;   // (a bad pattern is ignored)
    values[count++] = d;
  }
  for (uint32_t i = 0; i < count; ++i) s.dash[i] = values[i];
  s.dash_count = count;
  return true;
}
NATIVE(ctx_get_line_dash) {
  CTX();
  const CanvasState& s = bm->state();
  JsObject* a = vm.new_array();
  const uint32_t reps = s.dash_count % 2 ? 2 : 1;
  for (uint32_t r = 0; r < reps; ++r)
    for (uint32_t i = 0; i < s.dash_count; ++i) vm.array_push(a, num_value(s.dash[i]));
  *result = Value::make_object(a);
  return true;
}

// --- Images and pixels

NATIVE(ctx_draw_image) {
  CTX();
  if (!need_args(vm, argc, 3, "drawImage")) return false;
  const Value source = args[0];
  if (!is_source_element(source)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The provided value is not of type '(CSSImageValue or HTMLImageElement or SVGImageElement or HTMLVideoElement or HTMLCanvasElement or ImageBitmap or OffscreenCanvas or VideoFrame)'");
  if (argc != 3 && argc != 5 && argc != 9) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'drawImage': Valid arities are: [3, 5, 9], but 4 arguments provided.");
  double v[8];
  for (uint32_t i = 1; i < argc; ++i) {
    if (!vm.to_number(args[i], &v[i - 1])) return false;
    if (!finite(v[i - 1])) return true;
  }
  ImageSource src;
  bool clean = false;
  if (!source_pixels(vm, source, &src, &clean)) {
    dom::Node* n = node_of(source);
    if (n && n->is_tag("img")) {
      PageObjects::ImageState st(vm.allocator());
      objects.image_state(n, &st);
      if (st.broken) [[unlikely]] return throw_dom(vm, "InvalidStateError", "The HTMLImageElement provided is in the 'broken' state.");
    }
    return true;   // (not there yet: nothing to draw)
  }
  const double iw = src.width, ih = src.height;
  if (argc == 9 && (v[2] == 0 || v[3] == 0)) return true;   // (a source rectangle of no size paints nothing, and taints nothing)
  if (argc == 3) bm->draw_image(src, 0, 0, iw, ih, v[0], v[1], iw, ih);
  else if (argc == 5) bm->draw_image(src, 0, 0, iw, ih, v[0], v[1], v[2], v[3]);
  else bm->draw_image(src, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
  if (!clean) objects.taint_canvas(context_canvas(self));   // (HTML: once something not origin-clean is drawn, the canvas is never clean again)
  objects.mark_dirty();
  return true;
}

JsObject* make_image_data(DomBindings::Impl& c, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels) {
  Vm& vm = c.vm;
  String bytes(vm.allocator());
  const uint64_t count = uint64_t{w} * h;
  for (uint64_t i = 0; i < count; ++i) {
    const uint32_t p = pixels.empty() ? 0 : pixels[i];
    bytes.push_back(static_cast<char>((p >> 16) & 0xFF));
    bytes.push_back(static_cast<char>((p >> 8) & 0xFF));
    bytes.push_back(static_cast<char>(p & 0xFF));
    bytes.push_back(static_cast<char>(p >> 24));
  }
  JsObject* data = make_bytes(c, bytes.view(), true);
  JsObject* o = vm.new_object(c.image_data_proto);
  vm.define_named(o, "width", num_value(w));
  vm.define_named(o, "height", num_value(h));
  vm.define_named(o, "data", Value::make_object(data));
  vm.define_named(o, "colorSpace", str_value(vm, "srgb"));
  return o;
}

NATIVE(ctx_create_image_data) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  double w, h;
  if (argc == 1 && args[0].is_object()) {
    Value wv, hv;
    if (!vm.get_named(args[0], "width", &wv) || !vm.get_named(args[0], "height", &hv) || !vm.to_number(wv, &w) || !vm.to_number(hv, &h)) return false;
  } else {
    if (!need_args(vm, argc, 2, "createImageData") || !arg_number(vm, args, argc, 0, &w) || !arg_number(vm, args, argc, 1, &h)) return false;
  }
  w = w < 0 ? -w : w;
  h = h < 0 ? -h : h;
  if (!(w >= 1) || !(h >= 1)) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The source width or height is zero.");
  if (w * h > 8.0 * 1024 * 1024) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "The image data is too large.");
  *result = Value::make_object(make_image_data(c, static_cast<uint32_t>(w), static_cast<uint32_t>(h), ArrayView<const uint32_t>()));
  return true;
}

NATIVE(ctx_get_image_data) {
  CTX();
  if (!need_args(vm, argc, 4, "getImageData")) return false;
  NUM(0, x); NUM(1, y); NUM(2, w); NUM(3, h);
  if (!finite(x) || !finite(y) || !finite(w) || !finite(h)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "The provided double value is non-finite.");
  if (w < 0) { x += w; w = -w; }
  if (h < 0) { y += h; h = -h; }
  if (w < 1 || h < 1) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The source width or height is zero.");
  if (!objects.canvas_origin_clean(context_canvas(self))) [[unlikely]] return throw_tainted(vm, "getImageData' on 'CanvasRenderingContext2D");
  if (w * h > 8.0 * 1024 * 1024) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "The image data is too large.");
  const uint32_t iw = static_cast<uint32_t>(w), ih = static_cast<uint32_t>(h);
  List<uint32_t> pixels(vm.allocator());
  if (!pixels.reserve(uint64_t{iw} * ih)) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
  for (uint64_t i = 0; i < uint64_t{iw} * ih; ++i) pixels.push_back(0);
  if (!bm->get_image_data(static_cast<int32_t>(x), static_cast<int32_t>(y), iw, ih, pixels.view())) return true;
  *result = Value::make_object(make_image_data(impl(vm), iw, ih, pixels.view()));
  return true;
}

NATIVE(ctx_put_image_data) {
  CTX();
  if (!need_args(vm, argc, 3, "putImageData")) return false;
  uint32_t w = 0, h = 0;
  List<uint32_t> pixels(vm.allocator());
  if (!read_image_data(vm, args[0], &w, &h, &pixels)) return false;
  NUM(1, dx); NUM(2, dy);
  double dirty[4] = {0, 0, static_cast<double>(w), static_cast<double>(h)};
  if (argc >= 7) {
    for (int i = 0; i < 4; ++i)
      if (!vm.to_number(args[3 + i], &dirty[i])) return false;
  }
  if (!finite(dx) || !finite(dy)) return true;
  ImageSource src;
  src.pixels = pixels.view();
  src.width = w;
  src.height = h;
  src.pitch = w;
  bm->put_image_data(src, static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dirty[0]), static_cast<int32_t>(dirty[1]), static_cast<int32_t>(dirty[2]),
                     static_cast<int32_t>(dirty[3]));
  objects.mark_dirty();
  return true;
}

// --- <canvas>

NATIVE(canvas_get_context) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  DomBindings::Impl& c = impl(vm);
  if (!n->is_tag("canvas")) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "getContext is not a function");
  String kind(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &kind)) return false;
  const bool is_2d = kind.view().equals("2d");
  const bool is_gl = kind.view().equals("webgl") || kind.view().equals("experimental-webgl") || kind.view().equals("webgl2");
  const bool is_gpu = kind.view().equals("webgpu");
  const bool is_bitmap = kind.view().equals("bitmaprenderer");
  if (!is_2d && !is_gl && !is_gpu && !is_bitmap) {
    *result = Value::make_null();
    return true;
  }
  // a canvas keeps the first kind of context it was given
  Value existing, existing_kind;
  if (vm.get_plain(self.as_object(), key_of(vm, "__ctx"), &existing) && existing.is_object()) {
    String have(vm.allocator());
    if (vm.get_plain(self.as_object(), key_of(vm, "__ctxkind"), &existing_kind) && existing_kind.is_string()) have.assign(existing_kind.as_string()->view());
    const bool same = have.view().equals(kind.view()) || (is_gl && (have.view().equals("webgl") || have.view().equals("experimental-webgl")) && !kind.view().equals("webgl2")) ||
                      (is_gl && have.view().equals("experimental-webgl") && kind.view().equals("webgl"));
    *result = same ? existing : Value::make_null();
    return true;
  }
  if (is_gl || is_gpu) {
    Value hook;
    if (!vm.get_host_value(is_gl ? "__make_gl_context" : "__make_gpu_context", &hook) || !Vm::is_callable(hook)) {
      *result = Value::make_null();
      return true;
    }
    const Value call_args[2] = {str_value(vm, kind.view()), arg_at(args, argc, 1)};
    Value made;
    if (!vm.call(hook, self, call_args, 2, &made)) return false;
    if (made.is_object()) {
      vm.define(self.as_object(), key_of(vm, "__ctx"), made, 0);
      vm.define(self.as_object(), key_of(vm, "__ctxkind"), str_value(vm, kind.view()), 0);
      *result = made;
    } else {
      *result = Value::make_null();
    }
    return true;
  }
  PageObjects& objects = objs(vm);
  PageObjects::Lock lock(objects);
  CanvasBitmap* bm = objects.canvas(n->serial, attribute_size(n, "width", 300), attribute_size(n, "height", 150));
  if (!bm) {
    *result = Value::make_null();
    return true;
  }
  if (is_bitmap) {   // an ImageBitmapRenderingContext: the canvas shows the bitmaps it is given (transferFromImageBitmap), transparent black until then
    Value ctor, proto;
    JsObject* ctx = vm.new_plain();
    if (vm.get_named(Value::make_object(vm.global()), "ImageBitmapRenderingContext", &ctor) && ctor.is_object() && vm.get_plain(ctor.as_object(), vm.prototype_name(), &proto) &&
        proto.is_object())
      ctx->proto = proto.as_object();
    vm.define_named(ctx, "canvas", self, 0);
    vm.define(self.as_object(), key_of(vm, "__ctx"), Value::make_object(ctx), 0);
    vm.define(self.as_object(), key_of(vm, "__ctxkind"), str_value(vm, "bitmaprenderer"), 0);
    *result = Value::make_object(ctx);
    return true;
  }
  // attributes: { willReadFrequently, alpha, desynchronized } change nothing here
  JsObject* ctx = vm.new_host_object(c.canvas_context_proto, &kContextClass, reinterpret_cast<void*>(static_cast<uintptr_t>(n->serial)));
  vm.define_named(ctx, "canvas", self, kWritable);
  vm.define(self.as_object(), key_of(vm, "__ctx"), Value::make_object(ctx), 0);
  vm.define(self.as_object(), key_of(vm, "__ctxkind"), str_value(vm, "2d"), 0);
  *result = Value::make_object(ctx);
  return true;
}

// The canvas's pixels as a file of `type` (PNG when it is not one this browser writes) in `bytes`, and its media type in `mime`. False if the canvas has
// no pixels (a width or height of 0) or memory ran out.
bool canvas_encode(Vm& vm, dom::Node* n, StringView type, double quality, ByteBuffer* bytes, const char** mime_out) {
  for (const char* side : {"width", "height"}) {   // (a size of 0 is valid, and leaves no pixels; attribute_size takes it for the default)
    StringView v;
    uint64_t value = 1;
    if (dom::get_attribute(n, side, &v) && v.trimmed().parse_uint(&value) && value == 0) return false;
  }
  flush_gl(impl(vm), n->serial);
  PageObjects& objects = objs(vm);
  PageObjects::Lock lock(objects);
  if (!objects.canvas_origin_clean(n->serial)) [[unlikely]] return false;   // (the callers have thrown already; nothing of a tainted canvas is ever written out)
  CanvasBitmap* bm = objects.canvas(n->serial, attribute_size(n, "width", 300), attribute_size(n, "height", 150));
  if (!bm) return false;
  ImageSource src;
  if (!gl_cleared_pixels(impl(vm), n->serial, &src)) src = bm->snapshot();   // (a WebGL drawing buffer cleared after it was composited reads as cleared)
  media::Image image(vm.allocator());
  if (!image.create(src.width, src.height)) return false;
  const ArrayView<uint32_t> frame = image.frame(0);
  const bool jpeg = type.equals_ignore_case("image/jpeg") || type.equals_ignore_case("image/jpg");
  for (uint32_t y = 0; y < src.height; ++y)
    for (uint32_t x = 0; x < src.width; ++x) {
      uint32_t p = src.pixels[uint64_t{y} * src.pitch + x];
      if (jpeg) {   // (no alpha: over black)
        const uint32_t a = p >> 24;
        p = 0xFF000000u | (((((p >> 16) & 0xFF) * a + 127) / 255) << 16) | (((((p >> 8) & 0xFF) * a + 127) / 255) << 8) | (((p & 0xFF) * a + 127) / 255);
      }
      frame[uint64_t{y} * src.width + x] = p;
    }
  image.set_has_alpha(!jpeg);
  const char* mime = "image/png";
  bool ok;
  if (jpeg) {
    mime = "image/jpeg";
    const uint32_t q = quality >= 0 && quality <= 1 ? static_cast<uint32_t>(quality * 100) : 92;
    ok = media::encode_jpeg(image, q < 1 ? 1 : q, bytes);
  } else if (type.equals_ignore_case("image/webp")) {
    mime = "image/webp";
    ok = media::encode_webp(image, bytes);
  } else if (type.equals_ignore_case("image/bmp")) {
    mime = "image/bmp";
    ok = media::encode_bmp(image, bytes);
  } else {
    ok = media::encode_png(image, 6, bytes);
  }
  *mime_out = mime;
  return ok;
}

bool canvas_data_url(Vm& vm, dom::Node* n, StringView type, double quality, String* out) {
  ByteBuffer bytes(vm.allocator());
  const char* mime = nullptr;
  if (!canvas_encode(vm, n, type, quality, &bytes, &mime)) return false;
  out->assign("data:");
  out->append(mime);
  out->append(";base64,");
  base64_encode(bytes.view(), out);
  return true;
}

NATIVE(canvas_to_data_url) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (!n->is_tag("canvas")) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "toDataURL is not a function");
  if (!objs(vm).canvas_origin_clean(n->serial)) [[unlikely]] return throw_dom(vm, "SecurityError", "Failed to execute 'toDataURL' on 'HTMLCanvasElement': Tainted canvases may not be exported.");
  String type(vm.allocator());
  if (argc > 0 && !args[0].is_nullish() && !arg_text(vm, args[0], &type)) return false;
  double quality = -1;
  if (argc > 1 && args[1].is_number()) quality = args[1].u.number;
  String url(vm.allocator());
  if (!canvas_data_url(vm, n, type.view(), quality, &url)) {
    *result = str_value(vm, "data:,");
    return true;
  }
  *result = str_value(vm, url.view());
  return true;
}

// toBlob(callback, type, quality) (HTML): the pixels are written into a file now, and the callback gets a Blob of it (null when the canvas has no pixels,
// or memory ran out) from a task of its own, after the script that asked has ended (__canvas_blob in the prelude queues it).
NATIVE(canvas_to_blob) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (!n->is_tag("canvas")) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  const Value callback = arg_at(args, argc, 0);
  if (!Vm::is_callable(callback)) [[unlikely]]
    return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'toBlob' on 'HTMLCanvasElement': The callback provided as parameter 1 is not a function.");
  if (!objs(vm).canvas_origin_clean(n->serial)) [[unlikely]] return throw_dom(vm, "SecurityError", "Failed to execute 'toBlob' on 'HTMLCanvasElement': Tainted canvases may not be exported.");
  String type(vm.allocator());
  if (argc > 1 && !args[1].is_nullish() && !arg_text(vm, args[1], &type)) return false;
  ByteBuffer bytes(vm.allocator());
  const char* mime = nullptr;
  Value given[3] = {callback, Value::make_null(), str_value(vm, "")};
  if (canvas_encode(vm, n, type.view(), argc > 2 && args[2].is_number() ? args[2].u.number : -1, &bytes, &mime)) {
    JsString* file = vm.new_binary_string(StringView(bytes.view()));   // (bytes: one character each)
    if (!file) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
    given[1] = Value::make_string(file);
    given[2] = str_value(vm, mime);
  }
  Value hook;
  if (!vm.get_named(Value::make_object(vm.global()), "__canvas_blob", &hook) || !Vm::is_callable(hook)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "toBlob is not available");
  Value ignored;
  *result = Value();
  return vm.call(hook, Value(), given, 3, &ignored);
}

// OffscreenCanvas.transferToImageBitmap() (HTML): a new ImageBitmap gets the pixels, and the canvas a transparent black bitmap of the same size. The bitmap is
// origin-clean only if the canvas was (so a tainted canvas cannot be laundered through it). Scripts' ImageBitmaps are canvases that draw off the page. A WebGL
// canvas hands over its drawing buffer and gets a fresh one (whatever preserveDrawingBuffer says), as a resized one is: transparent black, depth 1, stencil 0.
// A WebGPU canvas's current texture was presented into its bitmap and destroyed by the prelude (__gpu_hand_over); `blank` (the second argument): it had
// none, and the bitmap is transparent black.
NATIVE(offscreen_transfer) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  const Value canvas = arg_at(args, argc, 0);
  dom::Node* n = node_of(canvas);
  if (!n || !n->is_tag("canvas")) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  Value kind;
  if (!vm.get_plain(canvas.as_object(), key_of(vm, "__ctxkind"), &kind) || !kind.is_string()) [[unlikely]]
    return throw_dom(vm, "InvalidStateError", "Failed to execute 'transferToImageBitmap' on 'OffscreenCanvas': Cannot transfer an ImageBitmap from an OffscreenCanvas with no context");
  const uint32_t w = attribute_size(n, "width", 300), h = attribute_size(n, "height", 150);
  dom::Node* copy = c.doc.create_element("canvas");
  if (!copy) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  String text(vm.allocator());
  text.append_uint(w);
  dom::set_attribute(copy, "width", text.view());
  text.clear();
  text.append_uint(h);
  dom::set_attribute(copy, "height", text.view());
  flush_gl(c, n->serial);
  PageObjects& objects = objs(vm);
  PageObjects::Lock lock(objects);
  if (w != 0 && h != 0) {
    CanvasBitmap* from = objects.canvas(n->serial, w, h);
    CanvasBitmap* to = objects.canvas(copy->serial, w, h);
    if (!from || !to) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
    const bool blank = Vm::to_boolean(arg_at(args, argc, 1));   // (a WebGPU canvas without a current texture: the bitmap is transparent black)
    if (!blank) {
      const ImageSource pixels = from->snapshot();
      if (!pixels.valid()) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
      to->put_image_data(pixels, 0, 0, 0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h));
    }
    const StringView k = kind.as_string()->view();
    const bool gl = k.equals("webgl") || k.equals("experimental-webgl") || k.equals("webgl2");
    if (gl) reset_gl_drawing_buffer(c, n->serial);
    from->clear_pixels();   // (every kind starts again from transparent black: 2d, WebGL, WebGPU, bitmaprenderer)
  }
  if (!objects.canvas_origin_clean(n->serial)) objects.taint_canvas(copy->serial);
  objects.mark_dirty();
  *result = node_value(c, copy);
  return true;
}

// ImageBitmapRenderingContext.transferFromImageBitmap(bitmap) (HTML), after the prelude's checks: the canvas shows the bitmap's pixels (made to fit its size)
// and takes its origin-clean flag; with null, transparent black and clean. (The prelude then detaches the bitmap.)
NATIVE(bitmap_renderer_transfer) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  if (!n || !n->is_tag("canvas")) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  const Value given = arg_at(args, argc, 1);
  dom::Node* from_node = given.is_nullish() ? nullptr : node_of(given);
  if (!given.is_nullish() && (!from_node || !from_node->is_tag("canvas"))) [[unlikely]]
    return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'transferFromImageBitmap' on 'ImageBitmapRenderingContext': parameter 1 is not of type 'ImageBitmap'.");
  const uint32_t w = attribute_size(n, "width", 300), h = attribute_size(n, "height", 150);
  PageObjects& objects = objs(vm);
  PageObjects::Lock lock(objects);
  bool clean = true;
  if (w != 0 && h != 0) {
    CanvasBitmap* to = objects.canvas(n->serial, w, h);
    if (!to) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
    to->clear_pixels();
    if (from_node) {
      const uint32_t bw = attribute_size(from_node, "width", 300), bh = attribute_size(from_node, "height", 150);
      CanvasBitmap* from = bw != 0 && bh != 0 ? objects.canvas(from_node->serial, bw, bh) : nullptr;
      const ImageSource pixels = from ? from->snapshot() : ImageSource();
      if (from && !pixels.valid()) [[unlikely]] return vm.throw_error(ErrorKind::RangeError, "Out of memory");
      if (from && bw == w && bh == h) to->put_image_data(pixels, 0, 0, 0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h));
      else if (from) (void)to->draw_image(pixels, 0, 0, bw, bh, 0, 0, w, h);   // (the canvas's own state: nothing was ever drawn with it, so a plain copy, scaled)
    }
  }
  if (from_node) clean = objects.canvas_origin_clean(from_node->serial);
  objects.set_bitmap_renderer_origin_clean(n->serial, clean);
  objects.mark_dirty();
  *result = Value();
  return true;
}

NATIVE(offscreen_canvas_constructor) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  if (!need_args(vm, argc, 2, "OffscreenCanvas")) return false;
  NUM(0, w); NUM(1, h);
  dom::Node* canvas = c.doc.create_element("canvas");
  if (!canvas) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  String text(vm.allocator());
  text.append_uint(static_cast<uint64_t>(w > 0 ? w : 0));
  dom::set_attribute(canvas, "width", text.view());
  text.clear();
  text.append_uint(static_cast<uint64_t>(h > 0 ? h : 0));
  dom::set_attribute(canvas, "height", text.view());
  *result = node_value(c, canvas);
  // (it is an OffscreenCanvas to scripts: convertToBlob, transferToImageBitmap, instanceof; the prelude gives that prototype the canvas's width and height)
  if (result->is_object() && c.offscreen_canvas_proto) result->as_object()->proto = c.offscreen_canvas_proto;
  return true;
}

}  // namespace

bool install_media(DomBindings::Impl& c) {
  Vm& vm = c.vm;
  JsObject* g = vm.global();
  JsObject* ep = c.element_proto;
  vm.define_native(g, "__video_quality", video_quality_native, 1);
  vm.define_native(g, "__offscreen_transfer", offscreen_transfer, 2);
  vm.define_native(g, "__bitmap_renderer_transfer", bitmap_renderer_transfer, 2);
  vm.define_native(ep, "play", el_play, 0);
  vm.define_native(ep, "pause", el_pause, 0);
  vm.define_native(ep, "load", el_load, 0);
  vm.define_native(ep, "fastSeek", el_fast_seek, 1);
  vm.define_native(ep, "canPlayType", el_can_play_type, 1);
  vm.define_native(ep, "captureStream", el_capture_stream, 0);
  vm.define_native(ep, "getContext", canvas_get_context, 1);
  vm.define_native(ep, "toDataURL", canvas_to_data_url, 0);
  vm.define_native(ep, "toBlob", canvas_to_blob, 1);

  c.thenable_proto = vm.new_plain();
  vm.define_native(c.thenable_proto, "then", thenable_then, 1);
  vm.define_native(c.thenable_proto, "catch", thenable_catch, 1);
  vm.define_native(c.thenable_proto, "finally", thenable_finally, 1);
  c.media_error_proto = vm.new_plain();
  {
    JsObject* f = vm.new_native([](Vm& v, const Value&, const Value*, uint32_t, Value*) { return v.throw_error(ErrorKind::TypeError, "Illegal constructor"); }, "MediaError", 0);
    vm.define(f, vm.prototype_name(), Value::make_object(c.media_error_proto), kNonConfigurable);
    vm.define(c.media_error_proto, vm.intern("constructor"), Value::make_object(f), kWritable);
    vm.define_named(g, "MediaError", Value::make_object(f), kWritable);
    const struct { const char* name; uint32_t value; } kCodes[] = {{"MEDIA_ERR_ABORTED", 1}, {"MEDIA_ERR_NETWORK", 2}, {"MEDIA_ERR_DECODE", 3}, {"MEDIA_ERR_SRC_NOT_SUPPORTED", 4}};
    for (const auto& code : kCodes) {
      vm.define_named(f, code.name, num_value(code.value), 0);
      vm.define_named(c.media_error_proto, code.name, num_value(code.value), 0);
    }
  }
  c.time_ranges_proto = vm.new_plain();
  vm.define_native(c.time_ranges_proto, "start", ranges_start, 1);
  vm.define_native(c.time_ranges_proto, "end", ranges_end, 1);

  auto make_class = [&](const char* name, NativeFn ctor, JsObject* proto, uint32_t arity) {
    JsObject* f = vm.new_native(ctor, name, arity);
    vm.define(f, vm.prototype_name(), Value::make_object(proto), kNonConfigurable);
    vm.define(proto, vm.intern("constructor"), Value::make_object(f), kWritable);
    vm.define_named(g, name, Value::make_object(f), kWritable);
    return f;
  };

  c.typed_array_proto = vm.new_plain();   // (the byte arrays themselves are the engine's)

  c.image_data_proto = vm.new_plain();
  make_class("ImageData", image_data_constructor, c.image_data_proto, 2);
  make_class("TimeRanges", [](Vm& v, const Value&, const Value*, uint32_t, Value*) { return v.throw_error(ErrorKind::TypeError, "Illegal constructor"); }, c.time_ranges_proto, 0);
  c.text_metrics_proto = vm.new_plain();
  make_class("TextMetrics", [](Vm& v, const Value&, const Value*, uint32_t, Value*) { return v.throw_error(ErrorKind::TypeError, "Illegal constructor"); }, c.text_metrics_proto, 0);

  // gradients, patterns, paths
  c.gradient_proto = vm.new_plain();
  vm.define_native(c.gradient_proto, "addColorStop", gradient_add_color_stop, 2);
  make_class("CanvasGradient", [](Vm& v, const Value&, const Value*, uint32_t, Value*) { return v.throw_error(ErrorKind::TypeError, "Illegal constructor"); }, c.gradient_proto, 0);
  c.pattern_proto = vm.new_plain();
  make_class("CanvasPattern", [](Vm& v, const Value&, const Value*, uint32_t, Value*) { return v.throw_error(ErrorKind::TypeError, "Illegal constructor"); }, c.pattern_proto, 0);
  c.path2d_proto = vm.new_plain();
  vm.define_native(c.path2d_proto, "moveTo", path_move_to, 2);
  vm.define_native(c.path2d_proto, "lineTo", path_line_to, 2);
  vm.define_native(c.path2d_proto, "bezierCurveTo", path_bezier, 6);
  vm.define_native(c.path2d_proto, "quadraticCurveTo", path_quad, 4);
  vm.define_native(c.path2d_proto, "arc", path_arc, 5);
  vm.define_native(c.path2d_proto, "arcTo", path_arc_to, 5);
  vm.define_native(c.path2d_proto, "ellipse", path_ellipse, 7);
  vm.define_native(c.path2d_proto, "rect", path_rect, 4);
  vm.define_native(c.path2d_proto, "roundRect", path_round_rect, 5);
  vm.define_native(c.path2d_proto, "closePath", path_close, 0);
  vm.define_native(c.path2d_proto, "addPath", path_add_path, 1);
  make_class("Path2D", path2d_constructor, c.path2d_proto, 1);

  // the 2D context
  JsObject* p = c.canvas_context_proto = vm.new_plain();
  struct Method {
    const char* name;
    NativeFn fn;
    uint32_t arity;
  };
  static const Method kMethods[] = {
      {"save", ctx_save, 0}, {"restore", ctx_restore, 0}, {"reset", ctx_reset, 0}, {"isContextLost", ctx_is_lost, 0},
      {"scale", ctx_scale, 2}, {"translate", ctx_translate, 2}, {"rotate", ctx_rotate, 1}, {"transform", ctx_transform, 6}, {"setTransform", ctx_set_transform, 6},
      {"resetTransform", ctx_reset_transform, 0}, {"getTransform", ctx_get_transform, 0},
      {"createLinearGradient", ctx_create_linear_gradient, 4}, {"createRadialGradient", ctx_create_radial_gradient, 6}, {"createConicGradient", ctx_create_conic_gradient, 3},
      {"createPattern", ctx_create_pattern, 2},
      {"beginPath", ctx_begin_path, 0}, {"closePath", ctx_close_path, 0}, {"moveTo", ctx_move_to, 2}, {"lineTo", ctx_line_to, 2}, {"bezierCurveTo", ctx_bezier, 6},
      {"quadraticCurveTo", ctx_quad, 4}, {"arc", ctx_arc, 5}, {"arcTo", ctx_arc_to, 5}, {"ellipse", ctx_ellipse, 7}, {"rect", ctx_rect, 4}, {"roundRect", ctx_round_rect, 5},
      {"fill", ctx_fill, 0}, {"stroke", ctx_stroke, 0}, {"clip", ctx_clip, 0}, {"isPointInPath", ctx_is_point_in_path, 2}, {"isPointInStroke", ctx_is_point_in_stroke, 2},
      {"fillRect", ctx_fill_rect, 4}, {"strokeRect", ctx_stroke_rect, 4}, {"clearRect", ctx_clear_rect, 4},
      {"fillText", ctx_fill_text, 3}, {"strokeText", ctx_stroke_text, 3}, {"measureText", ctx_measure_text, 1},
      {"setLineDash", ctx_set_line_dash, 1}, {"getLineDash", ctx_get_line_dash, 0},
      {"drawImage", ctx_draw_image, 3}, {"createImageData", ctx_create_image_data, 2}, {"getImageData", ctx_get_image_data, 4}, {"putImageData", ctx_put_image_data, 3},
  };
  for (const Method& m : kMethods) vm.define_native(p, m.name, m.fn, m.arity);
  make_class("CanvasRenderingContext2D", [](Vm& v, const Value&, const Value*, uint32_t, Value*) { return v.throw_error(ErrorKind::TypeError, "Illegal constructor"); }, p, 0);
  c.offscreen_canvas_proto = vm.new_plain();
  make_class("OffscreenCanvas", offscreen_canvas_constructor, c.offscreen_canvas_proto, 2);
  return !vm.halted();
}

JsObject* make_byte_array(DomBindings::Impl& c, StringView bytes) { return make_bytes(c, bytes, false); }

bool media_source_pixels(Vm& vm, const Value& v, ImageSource* src, bool* origin_clean) { return source_pixels(vm, v, src, origin_clean); }

bool byte_array_bytes(const Value& v, StringView* out) {
  ArrayView<uint8_t> bytes;
  if (!is_bytes(v) || !typed_array_bytes(v, &bytes)) return false;
  *out = bytes_as_text(ConstByteView(bytes.data(), bytes.size()));
  return true;
}

}  // namespace bind
}  // namespace browser
