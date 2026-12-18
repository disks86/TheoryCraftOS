/*
 * TheoryCraftOS
 * Copyright (C) 2026 Christopher Joseph Dean Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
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

#include "VideoEditor/Kdenlive.hpp"

#include "Math/FloatMath.hpp"
#include "Presentation/Xml.hpp"
#include "VideoEditor/Media.hpp"
#include "VideoEditor/Render.hpp"

namespace videoedit::kdenlive {

namespace xml = presentation::xml;

namespace {

// --- Limits on what a document may hold (it is untrusted)
constexpr uint32_t kMaxNodes = 65536;            // producers, playlists and tractors
constexpr uint32_t kMaxItems = 1u << 20;         // entries, blanks and tracks, all together
constexpr uint32_t kMaxProps = 1024;             // properties of one element
constexpr uint32_t kMaxFilters = 256;            // filters or transitions of one element
constexpr uint64_t kMaxValueBytes = 1u << 20;    // one property's value (a title's XML is the largest)
constexpr int64_t kMaxGuides = 4096;
// Clips taken from one document. The project finds a clip by looking through all of them, so building a much larger one would take
// minutes; real projects hold a few thousand.
constexpr uint32_t kMaxImportClips = 20000;

// The Kdenlive clip types (kdenlive's definitions.h, ClipType).
constexpr int kClipAudio = 1, kClipVideo = 2, kClipAV = 3, kClipColor = 4, kClipImage = 5, kClipText = 6, kClipTimeline = 17;
// The mark Kdenlive puts on the transitions and filters it adds itself (track compositing, track volume).
constexpr StringView kInternalAdded = "237";
// Wipes use MLT's own lumas, which MLT 7 makes when they are asked for (luma01 a horizontal bar, luma02 a vertical one): Kdenlive
// takes them as present wherever it is installed, where its own lumas (/usr/share/kdenlive/lumas/HD/linear_x.pgm and so on) are in a
// different folder for each kind of installation, and one it cannot find turns a wipe into another one.
constexpr StringView kLumaHorizontal = "luma01.pgm";
constexpr StringView kLumaVertical = "luma02.pgm";

// Kdenlive's Video Equalizer is ffmpeg's eq, which works on the studio-range brightness (Y from 16 to 235) and the colour (U, V)
// separately: Y' = 256 (contrast (Y / 255 - 1/2) + 1/2 + brightness), the colour times the saturation. The editor stretches each of
// R, G and B about the middle (factor f), adds its brightness (B, full range) and then pulls the colours towards their grey by its
// saturation, which in Y and colour is Y' = f (Y - 128) + 128 + B with the colour times f s. These give the same picture (to rounding
// and the clipping at the ends) for these settings:
constexpr double kStudioRange = 219.0 / 255;
struct EqSettings {
  double brightness = 0, contrast = 1, saturation = 1;
};
double editor_contrast_factor(int32_t contrast) { return contrast >= 0 ? 100.0 / (100 - contrast * 0.9) : (100.0 + contrast) / 100; }
EqSettings eq_from_editor(int32_t brightness, int32_t contrast, int32_t saturation) {
  const double f = editor_contrast_factor(contrast), b = brightness * 255 / 100;   // (the renderer's whole steps)
  EqSettings e;
  e.contrast = f * 255 / 256;
  e.brightness = (kStudioRange * (128 * (1 - f) + b) + 111.5 * f - 112) / 256;
  e.saturation = f * saturation / 100;
  return e;
}

// ===================================================================================================================================
// Numbers

int64_t clamp64(int64_t v, int64_t lo, int64_t hi) { return v < lo ? lo : v > hi ? hi : v; }

// A decimal number ("12", "-0.5", "1.25e3", also "0,5": old files were written with the locale's comma). False if it is none.
[[nodiscard]] bool parse_double(StringView text, double* out) {
  text = text.trimmed();
  uint64_t i = 0;
  const uint64_t n = text.size();
  bool negative = false;
  if (i < n && (text[i] == '-' || text[i] == '+')) negative = text[i++] == '-';
  double value = 0;
  bool digits = false;
  while (i < n && uint32_t(text[i] - '0') < 10) {
    value = value * 10 + (text[i++] - '0');
    digits = true;
  }
  if (i < n && (text[i] == '.' || text[i] == ',')) {
    ++i;
    double scale = 0.1;
    while (i < n && uint32_t(text[i] - '0') < 10) {
      value += (text[i++] - '0') * scale;
      scale *= 0.1;
      digits = true;
    }
  }
  if (!digits) [[unlikely]] return false;
  if (i < n && (text[i] == 'e' || text[i] == 'E')) {
    ++i;
    bool eneg = false;
    if (i < n && (text[i] == '-' || text[i] == '+')) eneg = text[i++] == '-';
    int32_t e = 0;
    bool edigits = false;
    while (i < n && uint32_t(text[i] - '0') < 10) {
      e = e < 400 ? e * 10 + (text[i] - '0') : e;
      ++i;
      edigits = true;
    }
    if (!edigits) [[unlikely]] return false;
    for (int32_t k = 0; k < e && value != 0 && value < 1e300 && value > 1e-300; ++k) value = eneg ? value / 10 : value * 10;
  }
  if (i != n) [[unlikely]] return false;
  *out = negative ? -value : value;
  return true;
}

[[nodiscard]] bool parse_int(StringView text, int64_t* out) {
  double d = 0;
  if (!parse_double(text, &d)) [[unlikely]] return false;
  if (d > 4e18 || d < -4e18) [[unlikely]] return false;
  *out = static_cast<int64_t>(d < 0 ? d - 0.5 : d + 0.5);
  return true;
}

int64_t round_to_int(double d) {
  if (d > 4e18) return int64_t{4000000000000000000};
  if (d < -4e18) return -int64_t{4000000000000000000};
  return static_cast<int64_t>(d < 0 ? d - 0.5 : d + 0.5);
}

// Appends a number with up to `decimals` digits after the point, trailing zeros left out ("1.5", "0", "-0.25").
[[nodiscard]] bool append_decimal(String* out, double value, uint32_t decimals) {
  int64_t scale = 1;
  for (uint32_t i = 0; i < decimals; ++i) scale *= 10;
  int64_t fixed = round_to_int(value * static_cast<double>(scale));
  if (fixed < 0 && !out->push_back('-')) [[unlikely]] return false;
  const uint64_t magnitude = fixed < 0 ? static_cast<uint64_t>(-fixed) : static_cast<uint64_t>(fixed);
  if (!out->append_uint(magnitude / static_cast<uint64_t>(scale))) [[unlikely]] return false;
  uint64_t frac = magnitude % static_cast<uint64_t>(scale);
  if (frac == 0) return true;
  char digits[20];
  uint32_t count = decimals;
  for (uint32_t i = decimals; i > 0; --i) {
    digits[i - 1] = static_cast<char>('0' + frac % 10);
    frac /= 10;
  }
  while (count > 0 && digits[count - 1] == '0') --count;
  return out->push_back('.') && out->append(StringView(digits, count));
}

double log10(double x) { return fmath::ln(x) / 2.302585092994046; }

// --- Time, after MLT's rules (mlt_property.c): a number is frames; "hh:mm:ss.sss" (or fewer parts) is a clock time; "hh:mm:ss:ff" a
// SMPTE time code (with ';' before the frames: drop-frame).
[[nodiscard]] bool parse_time(StringView text, const ProjectSettings& s, int64_t* frames) {
  text = text.trimmed();
  if (text.empty()) [[unlikely]] return false;
  const double fps = static_cast<double>(s.fps_num) / s.fps_den;
  uint32_t colons = 0;
  bool semicolon = false;
  for (const char c : text) {
    colons += c == ':';
    semicolon |= c == ';';
  }
  if (colons == 0 && !semicolon) return parse_int(text, frames);
  StringView parts[4];
  uint32_t count = 0;
  StringView rest = text;
  for (uint64_t i = 0; i <= rest.size(); ++i) {
    if (i == rest.size() || rest[i] == ':' || rest[i] == ';') {
      if (count == 4) [[unlikely]] return false;
      parts[count++] = rest.first(i);
      if (i == rest.size()) break;
      rest = rest.substr(i + 1);
      i = static_cast<uint64_t>(-1);
    }
  }
  if (count == 4 || semicolon) {
    if (count != 4) [[unlikely]] return false;
    uint64_t uh = 0, um = 0, us = 0, uf = 0;
    if (!parts[0].parse_uint(&uh) || !parts[1].parse_uint(&um) || !parts[2].parse_uint(&us) || !parts[3].parse_uint(&uf)) [[unlikely]] return false;
    if (uh > 100000 || um > 100000 || us > 100000 || uf > 100000) [[unlikely]] return false;
    const int64_t h = static_cast<int64_t>(uh), m = static_cast<int64_t>(um), sec = static_cast<int64_t>(us), f = static_cast<int64_t>(uf);
    const int64_t rate = round_to_int(fps);
    int64_t total = ((h * 60 + m) * 60 + sec) * rate + f;
    if (semicolon && rate > 0 && (rate == 30 || rate == 60)) {
      // Drop-frame: two (four at 60) frame numbers are left out every minute but every tenth.
      const int64_t drop = rate / 15, minutes = h * 60 + m;
      total -= drop * (minutes - minutes / 10);
    }
    *frames = total;
    return true;
  }
  // A clock time: floor(fps * h * 3600) + floor(fps * m * 60) + round(fps * s), as MLT counts it.
  double values[3] = {0, 0, 0};
  for (uint32_t i = 0; i < count; ++i) {
    if (!parse_double(parts[i], &values[3 - count + i])) [[unlikely]] return false;
    if (values[3 - count + i] < 0 || values[3 - count + i] > 1e7) [[unlikely]] return false;
  }
  const double fh = fps * values[0] * 3600, fm = fps * values[1] * 60;
  *frames = static_cast<int64_t>(fh) + static_cast<int64_t>(fm) + round_to_int(fps * values[2]);
  return true;
}

// A colour: "0xRRGGBBAA", "#RRGGBB", "#AARRGGBB", "r,g,b,a" (titles), or a name MLT knows ("black", "white"). 0xAARRGGBB.
[[nodiscard]] bool parse_color(StringView text, uint32_t* out) {
  text = text.trimmed();
  auto hex = [](StringView digits, uint64_t* v) {
    *v = 0;
    if (digits.empty() || digits.size() > 8) return false;
    for (const char c : digits) {
      const uint32_t d = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t((c | 0x20) - 'a') < 6 ? uint32_t((c | 0x20) - 'a') + 10 : 16;
      if (d > 15) return false;
      *v = *v << 4 | d;
    }
    return true;
  };
  uint64_t v = 0;
  if (text.starts_with("0x") || text.starts_with("0X")) {
    if (!hex(text.substr(2), &v)) [[unlikely]] return false;
    const uint32_t rgba = text.size() - 2 == 6 ? static_cast<uint32_t>(v << 8 | 0xFF) : static_cast<uint32_t>(v);
    *out = rgba >> 8 | rgba << 24;
    return true;
  }
  if (text.starts_with('#')) {
    if (!hex(text.substr(1), &v)) [[unlikely]] return false;
    *out = text.size() == 7 ? static_cast<uint32_t>(v | 0xFF000000u) : static_cast<uint32_t>(v);
    return true;
  }
  if (text.contains(',')) {
    uint32_t c[4] = {0, 0, 0, 255};
    uint32_t n = 0;
    StringView rest = text, token;
    while (rest.next_token(',', &token)) {
      int64_t value = 0;
      if (n == 4 || !parse_int(token, &value)) [[unlikely]] return false;
      c[n++] = static_cast<uint32_t>(clamp64(value, 0, 255));
    }
    if (n < 3) [[unlikely]] return false;
    *out = c[3] << 24 | c[0] << 16 | c[1] << 8 | c[2];
    return true;
  }
  if (text.equals_ignore_case("black")) return *out = 0xFF000000u, true;
  if (text.equals_ignore_case("white")) return *out = 0xFFFFFFFFu, true;
  return false;
}

// The mark the writer leaves on a fade that was a transition over the tracks below ("dissolve", "wipe-left", ...).
bool transition_from_name(StringView name, TransitionKind* out) {
  constexpr const char* kNames[] = {"dissolve", "wipe-left", "wipe-right", "wipe-up", "wipe-down"};
  for (uint8_t k = 0; k < static_cast<uint8_t>(TransitionKind::kCount); ++k)
    if (name.equals(kNames[k])) return *out = static_cast<TransitionKind>(k), true;
  return false;
}

// --- An index for looking things up by a key (open addressing): each slot holds the key's hash and the item's number. The caller
// says whether item i has the key, so two keys whose hashes are equal are still told apart.

uint64_t hash_text(StringView text) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (const char c : text) h = (h ^ static_cast<uint8_t>(c)) * 0x100000001b3ull;
  return h ^ h >> 31;
}
uint64_t hash_number(uint64_t v) {
  v = (v ^ v >> 30) * 0xbf58476d1ce4e5b9ull;
  v = (v ^ v >> 27) * 0x94d049bb133111ebull;
  return v ^ v >> 31;
}

class Index {
 public:
  explicit Index(allocators::IAllocator& a) : allocator_(a), slots_(a) {}
  // The item with that key (`same(i)` is true), or UINT32_MAX.
  template <typename Same>
  uint32_t find(uint64_t hash, Same same) const {
    const uint64_t size = slots_.count();
    if (size == 0) return UINT32_MAX;
    for (uint64_t at = hash & (size - 1);; at = (at + 1) & (size - 1)) {
      const Slot& slot = slots_[at];
      if (slot.item == 0) return UINT32_MAX;
      if (slot.hash == hash && same(slot.item - 1)) return slot.item - 1;
    }
  }
  // Adds item `item` (the caller checked it is not there). False if memory ran out.
  [[nodiscard]] bool add(uint64_t hash, uint32_t item) {
    if ((used_ + 1) * 2 > slots_.count() && !grow()) [[unlikely]] return false;
    put(hash, item);
    ++used_;
    return true;
  }

 private:
  struct Slot {
    uint64_t hash = 0;
    uint32_t item = 0;   // the item's number + 1; 0: free
  };
  void put(uint64_t hash, uint32_t item) {
    const uint64_t size = slots_.count();
    uint64_t at = hash & (size - 1);
    while (slots_[at].item != 0) at = (at + 1) & (size - 1);
    slots_[at] = Slot{hash, item + 1};
  }
  bool grow() {
    const uint64_t size = slots_.count() ? slots_.count() * 2 : 64;
    List<Slot> old(allocator_);
    if (!old.swap(slots_) || !slots_.resize(size)) [[unlikely]] {
      static_cast<void>(old.swap(slots_));
      return false;
    }
    for (Slot& slot : slots_) slot = Slot();
    for (const Slot& slot : old)
      if (slot.item != 0) put(slot.hash, slot.item - 1);
    return true;
  }
  allocators::IAllocator& allocator_;
  List<Slot> slots_;
  uint64_t used_ = 0;
};

// ===================================================================================================================================
// The document, as read

struct Prop {
  explicit Prop(allocators::IAllocator& a) : name(a), value(a) {}
  String name, value;
};

StringView find_prop(const List<Prop>& props, StringView name) {
  for (const Prop& p : props)
    if (p.name.view().equals(name)) return p.value.view();
  return StringView();
}
int64_t int_prop(const List<Prop>& props, StringView name, int64_t fallback) {
  int64_t v = 0;
  return parse_int(find_prop(props, name), &v) ? v : fallback;
}

// A filter, or a transition (they are read alike: in, out and properties).
struct Filter {
  explicit Filter(allocators::IAllocator& a) : in(a), out(a), props(a) {}
  String in, out;
  List<Prop> props;
  StringView service() const { return find_prop(props, "mlt_service"); }
  StringView kdenlive_id() const { return find_prop(props, "kdenlive_id"); }
  bool internal() const { return find_prop(props, "internal_added").equals(kInternalAdded); }
};

// An entry or a blank of a playlist, or a track of a tractor.
struct Item {
  explicit Item(allocators::IAllocator& a) : producer(a), in(a), out(a), length(a), hide(a), props(a), filters(a) {}
  bool blank = false;
  String producer, in, out, length, hide;
  List<Prop> props;
  List<UniquePointer<Filter>> filters;
};

enum class NodeKind : uint8_t { Producer, Playlist, Tractor };

struct Node {
  explicit Node(allocators::IAllocator& a) : id(a), in(a), out(a), props(a), items(a), filters(a), transitions(a) {}
  NodeKind kind = NodeKind::Producer;
  bool chain = false, links = false;
  String id, in, out;
  List<Prop> props;
  List<UniquePointer<Item>> items;              // a playlist's entries and blanks; a tractor's tracks
  List<UniquePointer<Filter>> filters;
  List<UniquePointer<Filter>> transitions;
  StringView prop(StringView name) const { return find_prop(props, name); }
  StringView service() const { return prop("mlt_service"); }
};

struct Document {
  explicit Document(allocators::IAllocator& a) : root(a), nodes(a), by_id(a), by_bin_id(a) {}
  String root;
  ProjectSettings settings;
  bool has_profile = false;
  uint32_t items = 0;
  List<UniquePointer<Node>> nodes;
  Index by_id;       // the nodes by their id (the first of an id counts)
  Index by_bin_id;   // the producers by kdenlive:id (but timewarp ones: those are the bin clip slowed down or sped up)
  const Node* find(StringView id) const {
    const uint32_t i = by_id.find(hash_text(id), [&](uint32_t n) { return nodes[n]->id.view().equals(id); });
    return i == UINT32_MAX ? nullptr : nodes[i].get();
  }
  const Node* find_bin(StringView bin_id) const {
    const uint32_t i = by_bin_id.find(hash_text(bin_id), [&](uint32_t n) { return nodes[n]->prop("kdenlive:id").equals(bin_id); });
    return i == UINT32_MAX ? nullptr : nodes[i].get();
  }
  // Fills the indexes once the nodes are read. False if memory ran out.
  [[nodiscard]] bool index() {
    for (uint32_t n = 0; n < nodes.count(); ++n) {
      const Node& node = *nodes[n];
      if (!find(node.id.view()) && !by_id.add(hash_text(node.id.view()), n)) [[unlikely]] return false;
      const StringView bin_id = node.prop("kdenlive:id");
      if (node.kind == NodeKind::Producer && !bin_id.empty() && !node.service().equals("timewarp") && !find_bin(bin_id) &&
          !by_bin_id.add(hash_text(bin_id), n)) [[unlikely]]
        return false;
    }
    return true;
  }
};

// --- Reading the XML

[[nodiscard]] bool read_attr(const xml::Reader& r, StringView name, String* out) {
  StringView raw;
  out->clear();
  if (!r.attribute_local(name, &raw)) return true;
  return xml::append_decoded(out, raw);
}

// Status of the parse: OutOfMemory, BadFile (too much of something) or Ok.
[[nodiscard]] Status read_property(xml::Reader& r, List<Prop>* props, allocators::IAllocator& a) {
  if (props->count() >= kMaxProps) [[unlikely]] {
    r.skip_element();
    return Status::Ok;
  }
  Prop p(a);
  if (!read_attr(r, "name", &p.name)) [[unlikely]] return Status::OutOfMemory;
  if (!r.read_text(&p.value)) [[unlikely]] return Status::OutOfMemory;
  if (p.value.size() > kMaxValueBytes) [[unlikely]] return Status::BadFile;
  if (p.name.empty()) return Status::Ok;
  return props->push_back(static_cast<Prop&&>(p)) ? Status::Ok : Status::OutOfMemory;
}

[[nodiscard]] Status read_filter(xml::Reader& r, List<UniquePointer<Filter>>* filters, allocators::IAllocator& a) {
  if (filters->count() >= kMaxFilters) [[unlikely]] return Status::BadFile;
  UniquePointer<Filter> f = UniquePointer<Filter>::make(a, a);
  if (!f || !read_attr(r, "in", &f->in) || !read_attr(r, "out", &f->out)) [[unlikely]] return Status::OutOfMemory;
  // (an attribute of the element is a property too, e.g. <filter mlt_service="..."/>)
  uint64_t cursor = 0;
  StringView name, raw;
  while (r.next_attribute(&cursor, &name, &raw)) {
    if (name.equals("in") || name.equals("out") || name.equals("id")) continue;
    Prop p(a);
    if (!p.name.assign(name) || !xml::append_decoded(&p.value, raw) || !f->props.push_back(static_cast<Prop&&>(p))) [[unlikely]]
      return Status::OutOfMemory;
  }
  if (!r.self_closing()) {
    const uint32_t depth = r.depth();
    while (r.next_child(depth)) {
      if (r.is("property")) {
        const Status s = read_property(r, &f->props, a);
        if (s != Status::Ok) [[unlikely]] return s;
      }
    }
  } else {
    r.next();
  }
  return filters->push_back(static_cast<UniquePointer<Filter>&&>(f)) ? Status::Ok : Status::OutOfMemory;
}

[[nodiscard]] Status read_item(xml::Reader& r, Document& doc, Node& node, allocators::IAllocator& a, bool blank) {
  if (doc.items >= kMaxItems) [[unlikely]] return Status::BadFile;
  ++doc.items;
  UniquePointer<Item> item = UniquePointer<Item>::make(a, a);
  if (!item) [[unlikely]] return Status::OutOfMemory;
  item->blank = blank;
  if (!read_attr(r, "producer", &item->producer) || !read_attr(r, "in", &item->in) || !read_attr(r, "out", &item->out) ||
      !read_attr(r, "length", &item->length) || !read_attr(r, "hide", &item->hide)) [[unlikely]]
    return Status::OutOfMemory;
  if (!r.self_closing()) {
    const uint32_t depth = r.depth();
    while (r.next_child(depth)) {
      Status s = Status::Ok;
      if (r.is("property")) s = read_property(r, &item->props, a);
      else if (r.is("filter")) s = read_filter(r, &item->filters, a);
      if (s != Status::Ok) [[unlikely]] return s;
    }
  } else {
    r.next();
  }
  return node.items.push_back(static_cast<UniquePointer<Item>&&>(item)) ? Status::Ok : Status::OutOfMemory;
}

[[nodiscard]] Status read_node(xml::Reader& r, Document& doc, NodeKind kind, allocators::IAllocator& a) {
  if (doc.nodes.count() >= kMaxNodes) [[unlikely]] return Status::BadFile;
  UniquePointer<Node> node = UniquePointer<Node>::make(a, a);
  if (!node) [[unlikely]] return Status::OutOfMemory;
  node->kind = kind;
  node->chain = r.is("chain");
  if (!read_attr(r, "id", &node->id) || !read_attr(r, "in", &node->in) || !read_attr(r, "out", &node->out)) [[unlikely]]
    return Status::OutOfMemory;
  if (!r.self_closing()) {
    const uint32_t depth = r.depth();
    while (r.next_child(depth)) {
      Status s = Status::Ok;
      if (r.is("property")) s = read_property(r, &node->props, a);
      else if (r.is("filter")) s = read_filter(r, &node->filters, a);
      else if (kind == NodeKind::Playlist && r.is("entry")) s = read_item(r, doc, *node, a, false);
      else if (kind == NodeKind::Playlist && r.is("blank")) s = read_item(r, doc, *node, a, true);
      else if (kind == NodeKind::Tractor && r.is("track")) s = read_item(r, doc, *node, a, false);
      else if (kind == NodeKind::Tractor && r.is("transition")) s = read_filter(r, &node->transitions, a);
      else if (kind == NodeKind::Tractor && r.is("multitrack")) {
        const uint32_t inner = r.depth();
        while (s == Status::Ok && r.next_child(inner))
          if (r.is("track")) s = read_item(r, doc, *node, a, false);
      } else if (r.is("link")) {
        node->links = true;
        r.skip_element();
      }
      if (s != Status::Ok) [[unlikely]] return s;
    }
  } else {
    r.next();
  }
  return doc.nodes.push_back(static_cast<UniquePointer<Node>&&>(node)) ? Status::Ok : Status::OutOfMemory;
}

[[nodiscard]] Status read_document(StringView text, Document& doc, allocators::IAllocator& a) {
  xml::Reader r(text);
  while (r.next() != xml::Event::Start)
    if (r.event() == xml::Event::Eof) [[unlikely]] return Status::BadFile;
  if (!r.is("mlt")) [[unlikely]] return Status::BadFile;
  if (!read_attr(r, "root", &doc.root)) [[unlikely]] return Status::OutOfMemory;
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    Status s = Status::Ok;
    if (r.is("profile")) {
      int64_t w = 0, h = 0, num = 0, den = 0;
      if (r.attribute_int("width", &w) && r.attribute_int("height", &h) && r.attribute_int("frame_rate_num", &num) &&
          r.attribute_int("frame_rate_den", &den) && w > 0 && h > 0 && num > 0 && den > 0 && w <= 65536 && h <= 65536 &&
          num <= 1000000 && den <= 1000000) {
        doc.settings.width = static_cast<uint32_t>(w);
        doc.settings.height = static_cast<uint32_t>(h);
        doc.settings.fps_num = static_cast<uint32_t>(num);
        doc.settings.fps_den = static_cast<uint32_t>(den);
        doc.has_profile = true;
      }
      r.skip_element();
    } else if (r.is("producer") || r.is("chain")) {
      s = read_node(r, doc, NodeKind::Producer, a);
    } else if (r.is("playlist")) {
      s = read_node(r, doc, NodeKind::Playlist, a);
    } else if (r.is("tractor")) {
      s = read_node(r, doc, NodeKind::Tractor, a);
    }
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (r.too_deep()) [[unlikely]] return Status::BadFile;
  return doc.index() ? Status::Ok : Status::OutOfMemory;
}

// --- A small JSON reader for the guides (an array of objects of strings and numbers).

struct Json {
  StringView text;
  uint64_t at = 0;
  void space() {
    while (at < text.size() && (text[at] == ' ' || text[at] == '\n' || text[at] == '\r' || text[at] == '\t')) ++at;
  }
  bool eat(char c) {
    space();
    if (at < text.size() && text[at] == c) return ++at, true;
    return false;
  }
  // A string, its escapes resolved (\uXXXX as UTF-8, surrogate pairs joined).
  bool string(String* out) {
    out->clear();
    if (!eat('"')) return false;
    while (at < text.size()) {
      const char c = text[at++];
      if (c == '"') return true;
      if (c != '\\') {
        if (!out->push_back(c)) return false;
        continue;
      }
      if (at >= text.size()) return false;
      const char e = text[at++];
      char plain = 0;
      switch (e) {
        case 'n': plain = '\n'; break;
        case 't': plain = '\t'; break;
        case 'r': plain = '\r'; break;
        case 'b': plain = '\b'; break;
        case 'f': plain = '\f'; break;
        case 'u': break;
        default: plain = e; break;
      }
      if (e != 'u') {
        if (!out->push_back(plain)) return false;
        continue;
      }
      uint32_t cp = 0;
      if (!hex4(&cp)) return false;
      if (cp >= 0xD800 && cp < 0xDC00 && at + 1 < text.size() && text[at] == '\\' && text[at + 1] == 'u') {
        at += 2;
        uint32_t low = 0;
        if (!hex4(&low)) return false;
        cp = low >= 0xDC00 && low < 0xE000 ? 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00) : 0xFFFD;
      } else if (cp >= 0xD800 && cp < 0xE000) {
        cp = 0xFFFD;
      }
      if (!utf8(out, cp)) return false;
    }
    return false;
  }
  bool hex4(uint32_t* cp) {
    if (at + 4 > text.size()) return false;
    *cp = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      const char c = text[at++];
      const uint32_t d = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t((c | 0x20) - 'a') < 6 ? uint32_t((c | 0x20) - 'a') + 10 : 16;
      if (d > 15) return false;
      *cp = *cp << 4 | d;
    }
    return true;
  }
  static bool utf8(String* out, uint32_t cp) {
    if (cp < 0x80) return out->push_back(static_cast<char>(cp));
    if (cp < 0x800) return out->push_back(static_cast<char>(0xC0 | cp >> 6)) && out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    if (cp < 0x10000)
      return out->push_back(static_cast<char>(0xE0 | cp >> 12)) && out->push_back(static_cast<char>(0x80 | (cp >> 6 & 0x3F))) &&
             out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    return out->push_back(static_cast<char>(0xF0 | cp >> 18)) && out->push_back(static_cast<char>(0x80 | (cp >> 12 & 0x3F))) &&
           out->push_back(static_cast<char>(0x80 | (cp >> 6 & 0x3F))) && out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
  // A number, as written.
  bool number(StringView* out) {
    space();
    const uint64_t start = at;
    while (at < text.size() && (uint32_t(text[at] - '0') < 10 || text[at] == '-' || text[at] == '+' || text[at] == '.' || text[at] == 'e' ||
                                text[at] == 'E'))
      ++at;
    *out = text.substr(start, at - start);
    return at > start;
  }
  // Passes over any value (nested no deeper than 32).
  bool skip(uint32_t depth = 0, String* scratch = nullptr) {
    space();
    if (at >= text.size() || depth > 32) return false;
    const char c = text[at];
    if (c == '"') return scratch && string(scratch);
    if (c == '{' || c == '[') {
      const char close = c == '{' ? '}' : ']';
      ++at;
      if (eat(close)) return true;
      do {
        if (c == '{') {
          if (!scratch || !string(scratch) || !eat(':')) return false;
        }
        if (!skip(depth + 1, scratch)) return false;
      } while (eat(','));
      return eat(close);
    }
    if (text.substr(at).starts_with("true")) return at += 4, true;
    if (text.substr(at).starts_with("false")) return at += 5, true;
    if (text.substr(at).starts_with("null")) return at += 4, true;
    StringView n;
    return number(&n);
  }
};

// ===================================================================================================================================
// Building the project

// A clip as the timeline holds it, before it is put in the project.
struct Placed {
  int64_t position = 0, length = 0, in = 0;
  uint32_t media = 0;            // the project's id
  uint16_t speed = 100;
  bool muted = false;
  uint8_t layer = 0;             // the playlist of the track it came from
  Effects fx;
  bool has_transition = false;
  TransitionKind transition = TransitionKind::Dissolve;
  int64_t transition_frames = 0;
};

// A media item found in the document: its key (the bin id, or the producer's own id) and what it became.
struct Known {
  explicit Known(allocators::IAllocator& a) : key(a) {}
  String key;
  uint32_t media = 0;            // 0: it could not be used
  int64_t frames = 0;            // its length in frames as the document says (0: unknown)
};

// The value of an MLT property that may be keyframed ("0=a;25=b", or "00:00:00.000=a" as Kdenlive writes a value that does not
// change): it is cut to its first keyframe's value. True when there is more than one keyframe (the value changes, which is lost).
bool first_keyframe(StringView* value) {
  const uint64_t semi = value->find(';');
  StringView first = semi == StringView::npos ? *value : value->first(semi);
  const StringView rest = semi == StringView::npos ? StringView() : value->substr(semi + 1);
  const uint64_t eq = first.find('=');
  if (eq != StringView::npos) first = first.substr(eq + 1);
  *value = first;
  return rest.contains('=');
}

class Importer {
 public:
  Importer(const Document& doc, StringView folder, const MediaServices* services, Project& project, Report& report)
      : doc_(doc), folder_(folder), services_(services), project_(project), report_(report), a_(project.allocator()), known_(a_), known_index_(a_) {}

  [[nodiscard]] Status run();

 private:
  const Node* sequence();
  const Node* bin() const { return doc_.find("main_bin"); }
  [[nodiscard]] Status add_bin_media();
  [[nodiscard]] Status media_for(const Node& producer, uint32_t* media, uint16_t* speed);
  [[nodiscard]] Status make_media(const Node& node, StringView key, uint32_t* media);
  [[nodiscard]] Status title_from(StringView xmldata, MediaItem* item);
  [[nodiscard]] bool resolve_path(StringView resource, String* out);
  [[nodiscard]] Status read_track(const Node& node, StringView hide, bool first);
  [[nodiscard]] Status gather(const Node& playlist, uint8_t layer, TrackKind kind, List<Placed>* clips);
  void read_effects(const List<UniquePointer<Filter>>& filters, int64_t entry_in, int64_t entry_out, TrackKind kind, Placed* clip);
  [[nodiscard]] Status place_clips(uint32_t track, List<Placed>& clips, const Node& tractor);
  [[nodiscard]] Status read_guides(const Node* seq);
  bool time(StringView text, int64_t* frames) const { return parse_time(text, project_.settings(), frames); }

  const Document& doc_;
  StringView folder_;
  const MediaServices* services_;
  Project& project_;
  Report& report_;
  allocators::IAllocator& a_;
  List<Known> known_;
  Index known_index_;   // known_ by key
  // The known item of a key, or nullptr.
  const Known* known(StringView key) const {
    const uint32_t i = known_index_.find(hash_text(key), [&](uint32_t n) { return known_[n].key.view().equals(key); });
    return i == UINT32_MAX ? nullptr : &known_[i];
  }
  [[nodiscard]] Status remember(Known&& k) {
    const uint64_t hash = hash_text(k.key.view());
    if (!known_index_.add(hash, static_cast<uint32_t>(known_.count()))) [[unlikely]] return Status::OutOfMemory;
    return known_.push_back(static_cast<Known&&>(k)) ? Status::Ok : Status::OutOfMemory;
  }
  uint32_t video_tracks_ = 0, audio_tracks_ = 0, clips_added_ = 0;
  bool dropped_tracks_ = false;
};

const Node* Importer::sequence() {
  // Kdenlive 23.04 and later: the bin names the timeline it shows; its tractor carries that uuid.
  if (const Node* b = bin()) {
    const StringView active = b->prop("kdenlive:docproperties.activetimeline");
    if (!active.empty()) {
      for (const UniquePointer<Node>& n : doc_.nodes)
        if (n->kind == NodeKind::Tractor && n->prop("kdenlive:uuid").equals(active)) return n.get();
    }
  }
  // Otherwise the last tractor (MLT plays the last producer), entered through the wrappers that hold one tractor each.
  const Node* top = nullptr;
  for (const UniquePointer<Node>& n : doc_.nodes)
    if (n->kind == NodeKind::Tractor) top = n.get();
  for (uint32_t guard = 0; top && guard < 8; ++guard) {
    if (top->items.count() != 1) break;
    const Node* inner = doc_.find(top->items[0]->producer.view());
    if (!inner || inner->kind != NodeKind::Tractor) break;
    top = inner;
  }
  return top;
}

bool Importer::resolve_path(StringView resource, String* out) {
  out->clear();
  if (resource.starts_with("file://")) resource = resource.substr(7);
  const bool absolute = resource.starts_with('/') || (resource.size() > 2 && resource[1] == ':' && (resource[2] == '/' || resource[2] == '\\'));
  if (!absolute && !folder_.empty()) {
    if (!out->append(folder_)) return false;
    if (!folder_.ends_with('/') && !out->push_back('/')) return false;
  }
  return out->append(resource);
}

// The text and look of a Kdenlive title (its XML: <kdenlivetitle> with QGraphicsTextItem and QGraphicsRectItem items).
Status Importer::title_from(StringView xmldata, MediaItem* item) {
  xml::Reader r(xmldata);
  while (r.next() != xml::Event::Start)
    if (r.event() == xml::Event::Eof) return Status::BadFile;
  if (!r.is("kdenlivetitle")) return Status::BadFile;
  int64_t width = project_.settings().width, height = project_.settings().height;
  int64_t v = 0;
  if (r.attribute_int("width", &v) && v > 0) width = v;
  if (r.attribute_int("height", &v) && v > 0) height = v;
  uint32_t texts = 0, others = 0;
  bool simplified = false;
  int64_t text_y = 0, text_h = 0, text_x = 0, text_w = 0;
  bool have_align = false;
  int64_t align = 0, px = 0;
  String scratch(a_);
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    if (r.is("background")) {
      StringView raw;
      uint32_t c = 0;
      if (r.attribute_local("color", &raw) && parse_color(raw, &c) && (c >> 24) != 0) simplified = true;
      continue;
    }
    if (!r.is("item")) continue;
    StringView type;
    r.attribute_local("type", &type);
    const bool is_text = type.equals("QGraphicsTextItem"), is_rect = type.equals("QGraphicsRectItem");
    if (!is_text && !is_rect) {
      ++others;
      continue;
    }
    if (is_text && texts++ > 0) {
      simplified = true;
      continue;
    }
    int64_t x = 0, y = 0;
    const uint32_t inner = r.depth();
    while (r.next_child(inner)) {
      if (r.is("position")) {
        double d = 0;
        StringView raw;
        if (r.attribute_local("x", &raw) && parse_double(raw, &d)) x = round_to_int(d);
        if (r.attribute_local("y", &raw) && parse_double(raw, &d)) y = round_to_int(d);
      } else if (r.is("content")) {
        StringView raw;
        if (is_rect) {
          uint32_t c = 0;
          if (r.attribute_local("brushcolor", &raw) && parse_color(raw, &c)) item->title.box = c;
          continue;
        }
        uint32_t c = 0;
        if (r.attribute_local("font-color", &raw) && parse_color(raw, &c)) item->title.color = c;
        double d = 0;
        if (r.attribute_local("font-pixel-size", &raw) && parse_double(raw, &d)) px = round_to_int(d);
        else if (r.attribute_local("font-size", &raw) && parse_double(raw, &d)) px = round_to_int(d);
        if (r.attribute_local("font-weight", &raw) && parse_double(raw, &d)) {
          // Qt 6 weights run 100..900 (bold 700), Qt 5 ones 0..99 (bold 75).
          item->title.bold = d >= 600 || (d > 62 && d < 100);
        }
        if (r.attribute_local("alignment", &raw) && parse_int(raw, &align)) have_align = true;
        if (r.attribute_local("box-width", &raw) && parse_double(raw, &d)) text_w = round_to_int(d);
        if (r.attribute_local("box-height", &raw) && parse_double(raw, &d)) text_h = round_to_int(d);
        if ((r.attribute_local("font-italic", &raw) && raw.equals("1")) || (r.attribute_local("font-underline", &raw) && raw.equals("1")) ||
            (r.attribute_local("font-outline", &raw) && !raw.equals("0") && !raw.empty()) ||
            (r.attribute_local("typewriter", &raw) && !raw.starts_with("0")))
          simplified = true;
        if (!r.read_text(&scratch) || !item->text.assign(scratch.view())) [[unlikely]] return Status::OutOfMemory;
        text_x = x;
        text_y = y;
      }
    }
  }
  if (texts == 0) return Status::BadFile;
  if (others > 0 || simplified) report_.note("Titles: pictures, shadows, outlines, italics and other items of Kdenlive titles are left out.");
  if (item->text.size() > Project::kMaxTextBytes) {
    String cut(a_);
    if (!cut.assign(item->text.view().first(Project::kMaxTextBytes)) || !item->text.assign(cut.view())) [[unlikely]] return Status::OutOfMemory;
    report_.note("Titles: a text longer than 4096 bytes is cut short.");
  }
  if (px > 0) item->title.size = static_cast<uint16_t>(clamp64(px * 1080 / height, 8, 720));
  if (text_h <= 0) {
    uint32_t lines = 1;
    for (const char c : item->text.view()) lines += c == '\n';
    text_h = static_cast<int64_t>(lines) * (px > 0 ? px : 96) * 6 / 5;
  }
  // Where the text stands: in the top, middle or bottom third; aligned by its alignment, or by where its middle is.
  const int64_t middle_y = text_y + text_h / 2;
  item->title.place = middle_y < height / 3 ? TextPlace::Top : middle_y > height * 2 / 3 ? TextPlace::Bottom : TextPlace::Middle;
  if (have_align && (align & 0x7) != 0 && text_w > width / 2) {
    item->title.align = (align & 4) ? TextAlign::Center : (align & 2) ? TextAlign::Right : TextAlign::Left;
  } else {
    const int64_t middle_x = text_x + (text_w > 0 ? text_w / 2 : 0);
    item->title.align = text_w <= 0 ? (text_x < width / 3 ? TextAlign::Left : TextAlign::Center)
                        : middle_x < width * 2 / 5 ? TextAlign::Left
                        : middle_x > width * 3 / 5 ? TextAlign::Right
                                                   : TextAlign::Center;
  }
  return Status::Ok;
}

// Makes a media item out of a producer (of the bin, or of the timeline when the document has no bin).
Status Importer::make_media(const Node& node, StringView key, uint32_t* media) {
  *media = 0;
  Known known(a_);
  if (!known.key.assign(key)) [[unlikely]] return Status::OutOfMemory;
  StringView service = node.service();
  StringView resource = node.prop("resource");
  if (service.equals("timewarp")) {
    service = node.prop("warp_service");
    if (service.empty()) service = "avformat";
    const StringView warp = node.prop("warp_resource");
    if (!warp.empty()) {
      resource = warp;
    } else {
      StringView speed, rest;
      if (resource.split_once(':', &speed, &rest)) resource = rest;
    }
  }
  const int64_t clip_type = int_prop(node.props, "kdenlive:clip_type", -1);
  int64_t frames = 0;
  if (!time(node.prop("length"), &frames) || frames <= 0 || frames >= INT32_MAX) frames = 0;
  if (frames == 0 && time(node.prop("out"), &frames) && frames >= 0 && frames < INT32_MAX) ++frames;
  else if (frames == 0) frames = 0;
  known.frames = frames;

  MediaItem item(a_);
  const StringView name = node.prop("kdenlive:clipname");
  Status s = Status::Ok;
  if (service.equals("color") || service.equals("colour")) {
    item.kind = MediaKind::Color;
    if (!parse_color(resource, &item.color)) item.color = 0xFF000000;
  } else if (service.equals("kdenlivetitle")) {
    item.kind = MediaKind::Title;
    s = title_from(node.prop("xmldata"), &item);
    if (s == Status::OutOfMemory) [[unlikely]] return s;
    if (s != Status::Ok) {
      report_.note("Titles: a title whose text could not be read is left out.");
      return remember(static_cast<Known&&>(known));
    }
  } else if (service.equals("qimage") || service.equals("pixbuf")) {
    if (resource.contains('%') || resource.contains(".all.")) {
      report_.note("Slideshow clips (a folder or numbered pictures) are left out.");
      return remember(static_cast<Known&&>(known));
    }
    item.kind = MediaKind::Picture;
    if (!resolve_path(resource, &item.path)) [[unlikely]] return Status::OutOfMemory;
  } else if (service.starts_with("avformat") || service.equals("loader") || (service.empty() && !resource.empty())) {
    const int64_t video_index = int_prop(node.props, "video_index", 0), audio_index = int_prop(node.props, "audio_index", 0);
    bool has_video = video_index >= 0 && clip_type != kClipAudio, has_audio = audio_index >= 0 && clip_type != kClipVideo;
    if (clip_type == kClipImage) {
      item.kind = MediaKind::Picture;
    } else {
      item.kind = has_video ? MediaKind::Video : MediaKind::Audio;
      item.has_video = has_video;
      item.has_audio = has_audio;
      if (!has_video && !has_audio) [[unlikely]] item.has_video = true;
    }
    if (!resolve_path(resource, &item.path)) [[unlikely]] return Status::OutOfMemory;
  } else {
    // Sequences used as clips, QML and Glaxnimate animations, generators...
    if (service.equals("tractor") || clip_type == kClipTimeline) report_.note("Sequences used as clips are left out.");
    else if (service.empty()) report_.note("Clips of an unknown kind are left out.");
    else {
      String line(a_);
      if (!line.append("Clips made by \"") || !line.append(service) || !line.append("\" are left out.")) [[unlikely]] return Status::OutOfMemory;
      report_.note(line.view());
    }
    return remember(static_cast<Known&&>(known));
  }

  // What the file holds: probed when it is there, the document's word otherwise.
  bool probed = false;
  if (services_ && services_->files && (item.kind == MediaKind::Video || item.kind == MediaKind::Audio || item.kind == MediaKind::Picture)) {
    MediaItem found(a_);
    ProbeResult pr = probe_media(*services_, item.path.view(), a_, &found);
    if (pr == ProbeResult::OutOfMemory) [[unlikely]] return Status::OutOfMemory;
    if (pr == ProbeResult::NotFound && !folder_.empty()) {
      // A project made on another machine names files where they were there: one of the same name next to the project is taken.
      const StringView p = item.path.view();
      const uint64_t slash = p.rfind('/');
      String nearby(a_);
      if (!nearby.append(folder_) || (!folder_.ends_with('/') && !nearby.push_back('/')) ||
          !nearby.append(slash == StringView::npos ? p : p.substr(slash + 1))) [[unlikely]]
        return Status::OutOfMemory;
      if (!nearby.view().equals(p)) {
        pr = probe_media(*services_, nearby.view(), a_, &found);
        if (pr == ProbeResult::OutOfMemory) [[unlikely]] return Status::OutOfMemory;
        if (pr == ProbeResult::Ok) {
          if (!item.path.assign(nearby.view())) [[unlikely]] return Status::OutOfMemory;
          report_.note("Media files that were not where the project says were found next to the project.");
        }
      }
    }
    if (pr == ProbeResult::Ok) {
      item.kind = found.kind;
      item.duration_us = found.duration_us;
      item.width = found.width;
      item.height = found.height;
      item.has_video = found.has_video;
      item.has_audio = found.has_audio;
      probed = true;
    }
  }
  if (!probed) {
    if (item.kind == MediaKind::Video || item.kind == MediaKind::Audio) item.duration_us = frames > 0 ? project_.frame_to_us(frames) : 0;
    int64_t w = 0, h = 0;
    w = int_prop(node.props, "meta.media.width", 0);
    h = int_prop(node.props, "meta.media.height", 0);
    item.width = static_cast<uint32_t>(clamp64(w, 0, 65535));
    item.height = static_cast<uint32_t>(clamp64(h, 0, 65535));
  }
  if (!name.empty()) {
    if (!item.name.assign(name.first(name.size() < Project::kMaxTextBytes ? name.size() : Project::kMaxTextBytes))) [[unlikely]] return Status::OutOfMemory;
  } else if (!item.path.empty()) {
    const StringView p = item.path.view();
    const uint64_t slash = p.rfind('/');
    if (!item.name.assign(slash == StringView::npos ? p : p.substr(slash + 1))) [[unlikely]] return Status::OutOfMemory;
  } else if (!item.name.assign(item.kind == MediaKind::Color ? StringView("Colour") : StringView("Title"))) [[unlikely]] {
    return Status::OutOfMemory;
  }
  if (item.path.size() > Project::kMaxTextBytes) {
    report_.note("Clips whose file path is longer than 4096 bytes are left out.");
    return remember(static_cast<Known&&>(known));
  }
  uint32_t id = 0;
  s = project_.add_media(static_cast<MediaItem&&>(item), &id);
  if (s == Status::OutOfMemory) [[unlikely]] return s;
  if (s != Status::Ok) report_.note("Bin clips beyond what the editor holds (4096) are left out.");
  else known.media = id;
  *media = known.media;
  return remember(static_cast<Known&&>(known));
}

Status Importer::add_bin_media() {
  const Node* b = bin();
  if (!b) return Status::Ok;
  for (const UniquePointer<Item>& entry : b->items) {
    if (entry->blank) continue;
    const Node* n = doc_.find(entry->producer.view());
    if (!n || n->kind != NodeKind::Producer) continue;   // (the sequences)
    const StringView key = n->prop("kdenlive:id");
    if (known(key.empty() ? n->id.view() : key)) continue;
    uint32_t media = 0;
    const Status s = make_media(*n, key.empty() ? n->id.view() : key, &media);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

// The media item of a timeline producer (found through its bin id), and the speed it plays at.
Status Importer::media_for(const Node& producer, uint32_t* media, uint16_t* speed) {
  *media = 0;
  *speed = 100;
  if (producer.service().equals("timewarp")) {
    double warp = 1;
    StringView text = producer.prop("warp_speed");
    if (text.empty()) {
      StringView before, after;
      if (producer.prop("resource").split_once(':', &before, &after)) text = before;
    }
    if (!parse_double(text, &warp) || warp == 0) warp = 1;
    if (warp < 0) {
      report_.note("Reversed clips (negative speed) are played forwards.");
      warp = -warp;
    }
    const int64_t percent = round_to_int(warp * 100);
    if (percent < 10 || percent > 1000) report_.note("Clip speeds below 10% or above 1000% are brought into that range.");
    *speed = static_cast<uint16_t>(clamp64(percent, 10, 1000));
  }
  if (producer.links) report_.note("Time remapping of clips is left out.");
  const StringView key_prop = producer.prop("kdenlive:id");
  const StringView key = key_prop.empty() ? producer.id.view() : key_prop;
  if (const Known* k = known(key)) return *media = k->media, Status::Ok;
  // Not in the bin: the bin clip of that id, or the producer itself.
  const Node* source = &producer;
  if (!key_prop.empty()) {
    if (const Node* n = doc_.find_bin(key_prop)) source = n;
  }
  return make_media(*source, key, media);
}

// The effects of a clip, from its filters. `entry_in`/`entry_out` are the clip's first and last frames in the producer.
void Importer::read_effects(const List<UniquePointer<Filter>>& filters, int64_t entry_in, int64_t entry_out, TrackKind kind, Placed* clip) {
  const ProjectSettings& s = project_.settings();
  for (const UniquePointer<Filter>& fp : filters) {
    const Filter& f = *fp;
    if (f.internal() || find_prop(f.props, "disable").equals("1")) continue;
    const StringView service = f.service(), id = f.kdenlive_id();
    int64_t fin = entry_in, fout = entry_out;
    if (!f.in.empty() && !time(f.in.view(), &fin)) fin = entry_in;
    if (!f.out.empty() && !time(f.out.view(), &fout)) fout = entry_out;
    const int64_t span = clamp64(fout - fin + 1, 0, clip->length);
    TransitionKind marked = TransitionKind::Dissolve;
    if (transition_from_name(find_prop(f.props, "tcos:transition"), &marked)) {
      // (written by this editor: a transition over the tracks below, which Kdenlive shows as a fade in)
      clip->has_transition = true;
      clip->transition = marked;
      clip->transition_frames = span > clip->transition_frames ? span : clip->transition_frames;
      continue;
    }
    if ((id.equals("fade_from_black") || id.equals("fade_to_black")) && find_prop(f.props, "level").contains('='))
      report_.note("Fades through black become fades to the tracks below (the same on the lowest track).");
    if (id.equals("fade_from_black") || id.equals("fadein") || (service.equals("volume") && id.equals("fade_in"))) {
      clip->fx.fade_in = span > clip->fx.fade_in ? span : clip->fx.fade_in;
      continue;
    }
    if (id.equals("fade_to_black") || id.equals("fadeout") || id.equals("fade_out")) {
      clip->fx.fade_out = span > clip->fx.fade_out ? span : clip->fx.fade_out;
      continue;
    }
    if (service.equals("qtblend") || service.equals("affine")) {
      StringView rect = find_prop(f.props, service.equals("affine") ? "transition.rect" : "rect");
      if (first_keyframe(&rect)) report_.note("Keyframed transforms are read at their first keyframe.");
      double v[5] = {0, 0, static_cast<double>(s.width), static_cast<double>(s.height), 1};
      uint32_t n = 0;
      StringView rest = rect.trimmed(), token;
      while (n < 5 && rest.next_token(' ', &token)) {
        if (token.empty()) continue;
        const bool percent = token.ends_with('%');
        double d = 0;
        if (!parse_double(percent ? token.first(token.size() - 1) : token, &d)) break;
        if (percent) d = n == 4 ? d / 100 : d * ((n & 1) ? s.height : s.width) / 100;
        v[n++] = d;
      }
      if (n >= 4 && v[2] > 0 && v[3] > 0) {
        // The picture is fitted into the rectangle; the editor's scale is a share of the frame, the offset of its middle.
        const double scale_w = v[2] * 100 / s.width, scale_h = v[3] * 100 / s.height;
        if (round_to_int(scale_w) != round_to_int(scale_h)) report_.note("Transforms that stretch a clip out of its proportions keep them.");
        const double scale = scale_w < scale_h ? scale_w : scale_h;
        const int64_t sc = round_to_int(scale);
        if (sc < 10 || sc > 400) report_.note("Clip sizes below 10% or above 400% are brought into that range.");
        clip->fx.scale = static_cast<uint16_t>(clamp64(sc, 10, 400));
        const double dw = static_cast<double>(s.width) * clip->fx.scale / 100, dh = static_cast<double>(s.height) * clip->fx.scale / 100;
        const double cx = v[0] + (v[2] - dw) / 2, cy = v[1] + (v[3] - dh) / 2;
        const int64_t ox = round_to_int((cx - (s.width - dw) / 2) * 100 / s.width), oy = round_to_int((cy - (s.height - dh) / 2) * 100 / s.height);
        if (ox < -100 || ox > 100 || oy < -100 || oy > 100) report_.note("Clips moved further than a frame's width or height are brought back to it.");
        clip->fx.offset_x = static_cast<int16_t>(clamp64(ox, -100, 100));
        clip->fx.offset_y = static_cast<int16_t>(clamp64(oy, -100, 100));
      }
      if (n >= 5) clip->fx.opacity = static_cast<uint8_t>(clamp64(round_to_int(v[4] * 100), 0, 100));
      double rotation = 0;
      if (parse_double(find_prop(f.props, service.equals("affine") ? "transition.rotate_x" : "rotation"), &rotation) && rotation != 0)
        report_.note("Rotation of clips is left out.");
      const int64_t mode = int_prop(f.props, "compositing", 0);
      if (mode != 0) report_.note("Blend modes of transforms are left out.");
      continue;
    }
    if (service.equals("avfilter.eq")) {
      double b = 0, c = 1, sat = 1, gamma = 1;
      // (a value that is missing or no number is the neutral one)
      if (!parse_double(find_prop(f.props, "av.brightness"), &b)) b = 0;
      if (!parse_double(find_prop(f.props, "av.contrast"), &c)) c = 1;
      if (!parse_double(find_prop(f.props, "av.saturation"), &sat)) sat = 1;
      if (parse_double(find_prop(f.props, "av.gamma"), &gamma) && gamma != 1) report_.note("Gamma (Video Equalizer) is left out.");
      // The other way round from eq_from_editor: the factor, then the brightness and saturation for it.
      // The editor's contrast: a factor of 100 / (100 - 0.9 c) above 0, (100 + c) / 100 below.
      const double f = c * 256 / 255;
      int64_t contrast = 0;
      if (f >= 1) contrast = round_to_int((100 - 100 / f) / 0.9);
      else contrast = round_to_int(f * 100 - 100);
      if (contrast < -100 || contrast > 100) report_.note("Contrast beyond what the editor holds is brought into its range.");
      clip->fx.contrast = static_cast<int16_t>(clamp64(contrast, -100, 100));
      const double fe = editor_contrast_factor(clip->fx.contrast);
      const double full = ((256 * b - 111.5 * fe + 112) / kStudioRange - 128 * (1 - fe)) * 100 / 255;
      if (full < -100.5 || full > 100.5) report_.note("Brightness beyond what the editor holds is brought into its range.");
      clip->fx.brightness = static_cast<int16_t>(clamp64(round_to_int(full), -100, 100));
      const int64_t saturation = fe > 0 ? round_to_int(sat * 100 / fe) : 100;
      if (saturation > 200) report_.note("Saturation above 200% is brought down to 200%.");
      clip->fx.saturation = static_cast<uint16_t>(clamp64(saturation, 0, 200));
      continue;
    }
    if (service.equals("brightness") && (id.equals("brightness") || id.empty())) {
      // Kdenlive's brightness multiplies; the editor's adds. A middle grey comes out the same.
      double level = 1;
      StringView text = find_prop(f.props, "level");
      if (first_keyframe(&text)) report_.note("Keyframed brightness is read at its first keyframe.");
      if (!parse_double(text, &level)) level = 1;
      report_.note("Brightness (a factor in Kdenlive) is turned into the editor's brightness, which adds: only middle tones match.");
      clip->fx.brightness = static_cast<int16_t>(clamp64(round_to_int((level - 1) * 50), -100, 100));
      continue;
    }
    if (service.equals("volume")) {
      StringView level = find_prop(f.props, "level");
      if (first_keyframe(&level)) report_.note("Keyframed volume is read at its first keyframe.");
      double gain = 1;
      double db = 0;
      if (!level.empty() && parse_double(level.ends_with("dB") ? level.first(level.size() - 2) : level, &db)) {
        gain = db <= -100 ? 0 : fmath::pow(10, db / 20);
      } else if (!parse_double(find_prop(f.props, "gain"), &gain)) {
        gain = 1;
      }
      const int64_t v = round_to_int(gain * 100);
      if (v > 400) report_.note("Volume above 400% is brought down to 400%.");
      clip->fx.volume = static_cast<uint16_t>(clamp64(v, 0, 400));
      continue;
    }
    if (service.equals("mute") || id.equals("mute")) {
      clip->muted = true;
      continue;
    }
    if (kind == TrackKind::Video && (service.equals("panner") || service.equals("audiolevel"))) continue;
    if (service.equals("audiolevel") || (service.equals("panner") && find_prop(f.props, "start").equals("0.5"))) continue;
    String line(a_);
    const StringView what = !id.empty() ? id : service;
    if (line.append("Effect \"") && line.append(what.empty() ? StringView("?") : what) && line.append("\" is left out.")) report_.note(line.view());
  }
  if (clip->fx.fade_in > clip->length) clip->fx.fade_in = clip->length;
  if (clip->fx.fade_out > clip->length) clip->fx.fade_out = clip->length;
}

// The clips of one playlist of a track, where they stand.
Status Importer::gather(const Node& playlist, uint8_t layer, TrackKind kind, List<Placed>* clips) {
  int64_t at = 0;
  for (const UniquePointer<Item>& ip : playlist.items) {
    const Item& item = *ip;
    if (item.blank) {
      int64_t length = 0;
      if (!time(item.length.view(), &length) || length < 0) [[unlikely]] return Status::BadFile;
      at += length;
      if (at > Project::kMaxFrames) [[unlikely]] return Status::BadFile;
      continue;
    }
    const Node* producer = doc_.find(item.producer.view());
    int64_t in = 0, out = 0;
    if (!item.in.empty() && !time(item.in.view(), &in)) [[unlikely]] return Status::BadFile;
    if (item.out.empty()) {
      if (!producer || !time(producer->prop("length"), &out)) out = in;
      else --out;
    } else if (!time(item.out.view(), &out)) [[unlikely]] {
      return Status::BadFile;
    }
    if (in < 0 || out < in || out - in >= Project::kMaxFrames) [[unlikely]] return Status::BadFile;
    const int64_t length = out - in + 1;
    const int64_t position = at;
    at += length;
    if (at > Project::kMaxFrames) [[unlikely]] return Status::BadFile;
    if (!producer) {
      report_.note("Clips whose producer is missing from the file are left out.");
      continue;
    }
    if (producer->kind != NodeKind::Producer) {
      report_.note("Sequences and playlists used as clips are left out.");
      continue;
    }
    Placed p;
    p.position = position;
    p.length = length;
    p.layer = layer;
    Status s = media_for(*producer, &p.media, &p.speed);
    if (s != Status::Ok) [[unlikely]] return s;
    if (p.media == 0) continue;
    // `in` is a frame of the producer: of the media slowed down or sped up when it is a timewarp one.
    p.in = p.speed == 100 ? in : round_to_int(static_cast<double>(in) * p.speed / 100);
    const MediaItem* m = project_.find_media(p.media);
    if (m && kind == TrackKind::Video && !m->has_video) {
      report_.note("Sound-only clips found on video tracks are left out.");
      continue;
    }
    if (m && kind == TrackKind::Audio && !m->has_audio) {
      report_.note("Clips without sound found on audio tracks are left out.");
      continue;
    }
    // A video track's clips play no sound in Kdenlive: theirs is on an audio track. Clips switched off on an audio track are muted.
    p.muted = kind == TrackKind::Video ? (m && m->has_audio) : find_prop(producer->props, "set.test_audio").equals("1");
    if (kind == TrackKind::Video && find_prop(producer->props, "set.test_image").equals("1")) {
      report_.note("Clips switched off on video tracks are left out.");
      continue;
    }
    read_effects(producer->filters, in, out, kind, &p);
    read_effects(item.filters, in, out, kind, &p);
    if (!clips->push_back(p)) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

// Puts a track's clips (from both of its playlists, sorted) in the project, turning Kdenlive's mixes (two clips that overlap, the
// later one in the other playlist, with a transition over the overlap) into the editor's transitions.
Status Importer::place_clips(uint32_t track, List<Placed>& gathered, const Node& tractor) {
  // In order of position: the two playlists' clips (each in order already, the first playlist's first) merged.
  List<Placed> clips(a_);
  {
    uint64_t second = 0;
    while (second < gathered.count() && gathered[second].layer == 0) ++second;
    uint64_t i = 0, j = second;
    while (i < second || j < gathered.count()) {
      const bool take_first = j >= gathered.count() || (i < second && gathered[i].position <= gathered[j].position);
      if (!clips.push_back(gathered[take_first ? i++ : j++])) [[unlikely]] return Status::OutOfMemory;
    }
  }
  for (uint64_t i = 1; i < clips.count(); ++i) {
    Placed& a = clips[i - 1];
    Placed& b = clips[i];
    if (b.position >= a.position + a.length) continue;
    const int64_t overlap = a.position + a.length - b.position;
    if (b.position <= a.position || overlap > b.length || b.position + b.length < a.position + a.length) {
      report_.note("Clips that cover each other on one track (other than in a mix) are cut where the later one starts.");
      a.length = b.position - a.position;
      if (a.length <= 0) {
        clips.remove_at(i - 1);
        --i;
      }
      continue;
    }
    // A mix: the transition of the track's tractor that covers it (luma or a wipe; mix for sound).
    TransitionKind kind = TransitionKind::Dissolve;
    bool found = false;
    for (const UniquePointer<Filter>& t : tractor.transitions) {
      int64_t tin = 0, tout = 0;
      if (!time(t->in.view(), &tin) || !time(t->out.view(), &tout)) continue;
      if (tin > b.position || tout < b.position) continue;
      found = true;
      const StringView service = t->service();
      if (service.equals("luma") || service.equals("composite")) {
        const StringView resource = find_prop(t->props, service.equals("composite") ? "luma" : "resource");
        const bool reverse = find_prop(t->props, "reverse").equals("1") ^ find_prop(t->props, "invert").equals("1") ^
                             find_prop(t->props, "luma_invert").equals("1");
        // (Kdenlive's linear lumas, or MLT's own bars)
        if (resource.ends_with("linear_x.pgm") || resource.ends_with(kLumaHorizontal)) kind = reverse ? TransitionKind::WipeRight : TransitionKind::WipeLeft;
        else if (resource.ends_with("linear_y.pgm") || resource.ends_with(kLumaVertical)) kind = reverse ? TransitionKind::WipeDown : TransitionKind::WipeUp;
        else if (!resource.empty()) report_.note("Mixes with other luma wipes than the linear ones become dissolves.");
      } else if (!service.equals("mix")) {
        report_.note("Mixes other than dissolves and wipes become dissolves.");
      }
      break;
    }
    if (!found) report_.note("Clips that cover each other on one track without a mix become a dissolve.");
    a.length = b.position - a.position;
    b.has_transition = true;
    b.transition = kind;
    b.transition_frames = overlap;
  }
  for (const Placed& p : clips) {
    if (p.length <= 0) continue;
    if (clips_added_ >= kMaxImportClips) {
      report_.note("Clips beyond the first 20000 are left out.");
      break;
    }
    ++clips_added_;
    uint32_t id = 0;
    Status s = project_.add_clip(track, p.media, p.position, p.in, 1, &id);
    if (s == Status::OutOfMemory) [[unlikely]] return s;
    if (s != Status::Ok) {
      report_.note("Clips that start past the end of their media are left out.");
      continue;
    }
    if (p.speed != 100) {
      s = project_.set_speed(id, p.speed);
      if (s == Status::OutOfMemory) [[unlikely]] return s;
    }
    s = project_.trim_end(id, p.position + p.length);
    if (s == Status::OutOfMemory) [[unlikely]] return s;
    if (s != Status::Ok) {
      // Longer than its media is (as far as the editor knows it): as much as the media has.
      const Clip* c = project_.clip(id);
      const MediaItem* m = project_.find_media(p.media);
      if (c && m) {
        const int64_t available = project_.available_frames(*m, c->in);
        const int64_t longest = available == INT64_MAX ? p.length : available * 100 / p.speed;
        if (longest > 1) static_cast<void>(project_.trim_end(id, p.position + (longest < p.length ? longest : p.length)));
      }
      report_.note("Clips longer than their media are shortened to it.");
    }
    const Clip* c = project_.clip(id);
    if (!c) continue;
    Effects fx = p.fx;
    if (fx.fade_in > c->length) fx.fade_in = c->length;
    if (fx.fade_out > c->length) fx.fade_out = c->length;
    s = project_.set_effects(id, fx);
    if (s == Status::OutOfMemory) [[unlikely]] return s;
    if (p.muted) {
      s = project_.set_muted(id, true);
      if (s == Status::OutOfMemory) [[unlikely]] return s;
    }
    if (p.has_transition) {
      s = project_.set_transition(id, p.transition, p.transition_frames < c->length ? p.transition_frames : c->length);
      if (s == Status::OutOfMemory) [[unlikely]] return s;
    }
  }
  return Status::Ok;
}

Status Importer::read_track(const Node& node, StringView hide, bool first) {
  // A Kdenlive track is a tractor of two playlists; a plain MLT track may be a playlist itself.
  const Node* playlists[2] = {nullptr, nullptr};
  const Node* tractor = nullptr;
  bool audio = false;
  if (node.kind == NodeKind::Tractor) {
    tractor = &node;
    uint32_t n = 0;
    for (const UniquePointer<Item>& t : node.items) {
      const Node* p = doc_.find(t->producer.view());
      if (!p || p->kind != NodeKind::Playlist) continue;
      if (n < 2) playlists[n++] = p;
      audio |= t->hide.equals("video");
    }
    audio |= node.prop("kdenlive:audio_track").equals("1");
    if (n == 0) {
      if (!first) report_.note("Tracks that hold no playlist (sequences used as tracks) are left out.");
      return Status::Ok;
    }
  } else if (node.kind == NodeKind::Playlist) {
    // The black track every Kdenlive timeline starts with is not a track of the user's.
    if (first && (node.id.view().equals("black_track") || doc_.find("main_bin"))) return Status::Ok;
    playlists[0] = &node;
    audio = node.prop("kdenlive:audio_track").equals("1") || hide.equals("video");
  } else {
    if (first) return Status::Ok;   // (the black producer itself)
    report_.note("Tracks that are a single producer are left out.");
    return Status::Ok;
  }
  const uint32_t count = project_.track_count();
  if (count >= Project::kMaxTracks) {
    dropped_tracks_ = true;
    return Status::Ok;
  }
  const TrackKind kind = audio ? TrackKind::Audio : TrackKind::Video;
  // MLT stacks tracks bottom to top; the editor lists them top to bottom: each new one goes on top.
  uint32_t id = 0;
  Status s = project_.insert_track(0, kind, &id);
  if (s != Status::Ok) [[unlikely]] return s;
  (audio ? audio_tracks_ : video_tracks_)++;
  const StringView name = tractor ? tractor->prop("kdenlive:track_name") : node.prop("kdenlive:track_name");
  if (!name.empty() && name.size() <= Project::kMaxTextBytes) {
    s = project_.rename_track(0, name);
    if (s == Status::OutOfMemory) [[unlikely]] return s;
  }
  List<Placed> clips(a_);
  for (uint8_t layer = 0; layer < 2; ++layer) {
    if (!playlists[layer]) continue;
    s = gather(*playlists[layer], layer, kind, &clips);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (tractor) {
    for (const UniquePointer<Filter>& f : tractor->filters) {
      if (f->internal() || find_prop(f->props, "disable").equals("1")) continue;
      report_.note("Effects on whole tracks are left out.");
    }
  }
  s = place_clips(0, clips, tractor ? *tractor : node);
  if (s != Status::Ok) [[unlikely]] return s;
  const bool both = hide.equals("both");
  const bool locked = (tractor ? tractor->prop("kdenlive:locked_track") : node.prop("kdenlive:locked_track")).equals("1");
  s = project_.set_track_flags(0, audio && both, !audio && (both || hide.equals("video")), locked);
  return s == Status::OutOfMemory ? s : Status::Ok;
}

Status Importer::read_guides(const Node* seq) {
  StringView json = seq ? seq->prop("kdenlive:sequenceproperties.guides") : StringView();
  if (json.empty()) {
    if (const Node* b = bin()) json = b->prop("kdenlive:docproperties.guides");
  }
  if (json.empty()) return Status::Ok;
  Json j{json};
  String key(a_), comment(a_), scratch(a_);
  if (!j.eat('[')) {
    report_.note("The guides could not be read.");
    return Status::Ok;
  }
  if (j.eat(']')) return Status::Ok;
  int64_t count = 0;
  do {
    if (!j.eat('{')) break;
    int64_t pos = -1;
    comment.clear();
    if (!j.eat('}')) {
      do {
        if (!j.string(&key) || !j.eat(':')) return report_.note("The guides could not be read."), Status::Ok;
        if (key.view().equals("comment")) {
          if (!j.string(&comment)) return report_.note("The guides could not be read."), Status::Ok;
        } else if (key.view().equals("pos")) {
          StringView n;
          double d = 0;
          if (!j.number(&n) || !parse_double(n, &d)) return report_.note("The guides could not be read."), Status::Ok;
          pos = round_to_int(d);
        } else if (!j.skip(0, &scratch)) {
          return report_.note("The guides could not be read."), Status::Ok;
        }
      } while (j.eat(','));
      if (!j.eat('}')) return report_.note("The guides could not be read."), Status::Ok;
    }
    if (pos < 0 || pos >= Project::kMaxFrames) continue;
    if (++count > kMaxGuides) break;
    StringView text = comment.view();
    if (text.size() > Project::kMaxTextBytes) text = text.first(Project::kMaxTextBytes);
    const Status s = project_.add_guide(pos, text);
    if (s == Status::OutOfMemory) [[unlikely]] return s;
  } while (j.eat(','));
  return Status::Ok;
}

Status Importer::run() {
  // The settings: the profile's size (made even and kept in range) and frame rate.
  ProjectSettings settings;
  if (doc_.has_profile) {
    const ProjectSettings& p = doc_.settings;
    settings.width = static_cast<uint32_t>(clamp64(p.width & ~1u, 16, 8192));
    settings.height = static_cast<uint32_t>(clamp64(p.height & ~1u, 16, 8192));
    settings.fps_num = p.fps_num;
    settings.fps_den = p.fps_den;
    if (settings.width != p.width || settings.height != p.height) report_.note("The frame size is made even and kept between 16 and 8192.");
    if (!settings_valid(settings)) {
      settings.fps_num = 30;
      settings.fps_den = 1;
      report_.note("A frame rate outside 1 to 240 frames a second is set to 30.");
    }
  } else {
    report_.note("The file has no profile: the frame size and rate are the editor's own.");
  }
  Status s = project_.reset(settings);
  if (s != Status::Ok) [[unlikely]] return s;
  project_.begin_group();
  while (project_.track_count() > 1) {
    s = project_.remove_track(0);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  // (the last of the empty tracks reset() made goes once there are others)

  const Node* seq = sequence();
  if (!seq) [[unlikely]] return Status::BadFile;
  uint32_t sequences = 0;
  for (const UniquePointer<Node>& n : doc_.nodes)
    sequences += n->kind == NodeKind::Tractor && n->prop("kdenlive:producer_type").equals("17");
  if (sequences > 1) report_.note("Only the open sequence is read: the others are left out.");

  s = add_bin_media();
  if (s != Status::Ok) [[unlikely]] return s;

  bool first = true;
  for (const UniquePointer<Item>& t : seq->items) {
    const Node* n = doc_.find(t->producer.view());
    if (!n) {
      first = false;
      continue;
    }
    s = read_track(*n, t->hide.view(), first);
    if (s != Status::Ok) [[unlikely]] return s;
    first = false;
  }
  if (project_.track_count() <= 1 && video_tracks_ + audio_tracks_ == 0) [[unlikely]] return Status::BadFile;
  // The empty track reset() left is the bottom one.
  s = project_.remove_track(project_.track_count() - 1);
  if (s != Status::Ok) [[unlikely]] return s;
  if (dropped_tracks_) report_.note("Tracks beyond what the editor holds (32) are left out.");

  for (const UniquePointer<Filter>& t : seq->transitions) {
    if (t->internal()) continue;
    const StringView id = t->kdenlive_id();
    String line(a_);
    if (line.append("Composition \"") && line.append(id.empty() ? t->service() : id) && line.append("\" is left out.")) report_.note(line.view());
  }
  for (const UniquePointer<Filter>& f : seq->filters)
    if (!f->internal() && !find_prop(f->props, "disable").equals("1")) report_.note("Effects on the whole timeline are left out.");
  if (seq->prop("kdenlive:sequenceproperties.groups").contains("children")) report_.note("Clip groups are not kept.");

  s = read_guides(seq);
  if (s != Status::Ok) [[unlikely]] return s;
  project_.end_group();
  project_.clear_history();
  project_.mark_saved();
  return Status::Ok;
}

// ===================================================================================================================================
// Writing

// The editor's name of a transition, for the mark it leaves on what it writes (see write_entry()).
constexpr const char* kTransitionMarks[] = {"dissolve", "wipe-left", "wipe-right", "wipe-up", "wipe-down"};
StringView transition_name_of(TransitionKind kind) {
  return static_cast<uint8_t>(kind) < static_cast<uint8_t>(TransitionKind::kCount) ? StringView(kTransitionMarks[static_cast<uint8_t>(kind)]) : StringView();
}

// A mix runs from the clip in playlist 0 to the one in playlist 1 (reversed: the other way round), and a linear luma wipe uncovers the
// incoming clip from the left (or top) when it is not reversed, from the right (bottom) when it is. So a wipe from the left or top wants
// its incoming clip in playlist 1, one from the right or bottom in playlist 0.
uint8_t wanted_layer(TransitionKind kind) { return kind == TransitionKind::WipeLeft || kind == TransitionKind::WipeUp ? 1 : 0; }

bool put(String* out, StringView text) { return out->append(text); }
bool put_escaped(String* out, StringView text) { return xml::append_escaped(out, text); }
bool put_attr(String* out, StringView name, StringView value) {
  return out->push_back(' ') && out->append(name) && out->append("=\"") && xml::append_escaped(out, value, true) && out->push_back('"');
}
bool put_attr_int(String* out, StringView name, int64_t value) {
  return out->push_back(' ') && out->append(name) && out->append("=\"") && out->append_int(value) && out->push_back('"');
}
bool prop(String* out, StringView indent, StringView name, StringView value) {
  return out->append(indent) && out->append("<property name=\"") && out->append(name) && out->append("\">") && put_escaped(out, value) &&
         out->append("</property>\n");
}
bool prop_int(String* out, StringView indent, StringView name, int64_t value) {
  return out->append(indent) && out->append("<property name=\"") && out->append(name) && out->append("\">") && out->append_int(value) &&
         out->append("</property>\n");
}
bool prop_decimal(String* out, StringView indent, StringView name, double value, uint32_t decimals) {
  return out->append(indent) && out->append("<property name=\"") && out->append(name) && out->append("\">") && append_decimal(out, value, decimals) &&
         out->append("</property>\n");
}

bool append_hex8(String* out, uint32_t v) {
  static constexpr char kHex[] = "0123456789abcdef";
  for (int32_t shift = 28; shift >= 0; shift -= 4)
    if (!out->push_back(kHex[(v >> shift) & 0xF])) return false;
  return true;
}

// "0xRRGGBBAA", as MLT's colour producer takes it.
bool append_mlt_color(String* out, uint32_t argb) { return out->append("0x") && append_hex8(out, argb << 8 | argb >> 24); }
// "r,g,b,a", as Kdenlive's titles write colours.
bool append_title_color(String* out, uint32_t argb) {
  return out->append_uint(argb >> 16 & 0xFF) && out->push_back(',') && out->append_uint(argb >> 8 & 0xFF) && out->push_back(',') &&
         out->append_uint(argb & 0xFF) && out->push_back(',') && out->append_uint(argb >> 24);
}

bool append_json_string(String* out, StringView text) {
  static constexpr char kHex[] = "0123456789abcdef";
  if (!out->push_back('"')) return false;
  for (const char c : text) {
    const uint8_t u = static_cast<uint8_t>(c);
    bool ok = true;
    if (c == '"' || c == '\\') ok = out->push_back('\\') && out->push_back(c);
    else if (c == '\n') ok = out->append("\\n");
    else if (u < 0x20) ok = out->append("\\u00") && out->push_back(kHex[u >> 4]) && out->push_back(kHex[u & 15]);
    else ok = out->push_back(c);
    if (!ok) return false;
  }
  return out->push_back('"');
}

class Exporter {
 public:
  Exporter(const Project& project, StringView folder, String* out, Report& report)
      : p_(project), folder_(folder), o_(out), report_(report), a_(project.allocator()), tracks_(a_), layer_(a_), media_by_id_(a_), longest_(a_) {}
  [[nodiscard]] Status run();

 private:
  // A track of the Kdenlive timeline, bottom to top as MLT stacks them.
  struct OutTrack {
    uint32_t source = 0;      // the project's track index
    bool audio = false;
    bool companion = false;   // the sound of a video track's clips
  };
  bool relative_path(StringView path, String* out) const;
  bool write_producer(const MediaItem& m, StringView id, uint32_t bin_id, int64_t length, int variant, uint16_t speed);
  bool write_title_xml(const MediaItem& m, String* out);
  bool producer_id(String* out, uint32_t media_index, int variant, uint16_t speed) const;
  bool write_entry(const Clip& c, int64_t cut_length, uint32_t media_index, bool audio, bool muted_variant, bool lead_in);
  bool write_playlist(uint32_t index, const OutTrack& t, uint8_t layer);
  bool write_track_tractor(uint32_t index, const OutTrack& t);
  bool clip_sound(const Clip& c) const;
  uint32_t media_index(uint32_t id) const;
  int64_t media_length(const MediaItem& m) const;
  void assign_layers(const Track& t);
  bool make_uuid(String* out, uint32_t salt) const;

  const Project& p_;
  StringView folder_;
  String* o_;
  Report& report_;
  allocators::IAllocator& a_;
  List<OutTrack> tracks_;
  List<uint8_t> layer_;   // (scratch) the playlist each clip of a track goes in
  Index media_by_id_;     // the bin's items by id
  List<int64_t> longest_; // by item: the furthest frame of it a clip uses
  UniquePointer<font::FontSet> fonts_;   // made for the first title, to lay it out as the renderer does
  int64_t duration_ = 0;
  uint32_t mirrored_wipes_ = 0, short_mixes_ = 0;
};

uint32_t Exporter::media_index(uint32_t id) const {
  return media_by_id_.find(hash_number(id), [&](uint32_t i) { return p_.media_at(i).id == id; });
}

// How long a producer is: a file's length, or (pictures, colours, titles) as long as the longest use of it, at least 5 seconds.
int64_t Exporter::media_length(const MediaItem& m) const {
  const int64_t frames = p_.media_frames(m);
  if (frames > 0) return frames;
  int64_t longest = p_.us_to_frame(5000000);
  const uint32_t mi = media_index(m.id);
  if (mi != UINT32_MAX && mi < longest_.count() && longest_[mi] > longest) longest = longest_[mi];
  return longest < 1 ? 1 : longest;
}

bool Exporter::relative_path(StringView path, String* out) const {
  out->clear();
  if (!folder_.empty() && path.starts_with(folder_)) {
    StringView rest = path.substr(folder_.size());
    if (folder_.ends_with('/') || rest.starts_with('/')) {
      if (rest.starts_with('/')) rest = rest.substr(1);
      if (!rest.empty()) return out->append(rest);
    }
  }
  return out->append(path);
}

// The variants of a media item's producer: 0 the bin's, 1 a video track's (its sound off), 2 an audio track's (its picture off),
// 3 a muted clip's on an audio track (both off: Kdenlive's "disabled" clip).
bool Exporter::producer_id(String* out, uint32_t media_index, int variant, uint16_t speed) const {
  out->clear();
  if (!out->append(variant == 0 ? "producer" : variant == 1 ? "video" : variant == 2 ? "audio" : "muted") || !out->append_uint(media_index)) return false;
  if (speed != 100 && (!out->append("_speed") || !out->append_uint(speed))) return false;
  return true;
}

bool Exporter::write_title_xml(const MediaItem& m, String* x) {
  const ProjectSettings& s = p_.settings();
  const int64_t w = s.width, h = s.height;
  if (!fonts_) {
    fonts_ = UniquePointer<font::FontSet>::make(a_, a_);
    if (!fonts_ || !fonts_->add_bundled_fonts()) [[unlikely]] {
      fonts_.reset();
      return false;
    }
  }
  // Placed as the renderer places it: Kdenlive's text item starts at its position, its lines aligned in a box as wide as the space
  // between the margins, and the box behind it is the rectangle the renderer fills.
  const TitleLayout l = layout_title(*fonts_, m, w, h);
  const int64_t px = l.px, block = l.block, top = l.top, margin_x = l.margin_x, box_w = w - 2 * margin_x;
  const int qt_align = m.title.align == TextAlign::Left ? 1 : m.title.align == TextAlign::Right ? 2 : 4;
  bool ok = put(x, "<kdenlivetitle LC_NUMERIC=\"C\"") && put_attr_int(x, "width", w) && put_attr_int(x, "height", h) &&
            put_attr_int(x, "duration", media_length(m)) && put_attr_int(x, "out", media_length(m) - 1) && put(x, ">\n");
  if (ok && (m.title.box >> 24)) {
    ok = put(x, " <item type=\"QGraphicsRectItem\" z-index=\"0\">\n  <position") && put_attr_int(x, "x", l.box_x) &&
         put_attr_int(x, "y", l.box_y) && put(x, ">\n   <transform>1,0,0,0,1,0,0,0,1</transform>\n  </position>\n  <content brushcolor=\"") &&
         append_title_color(x, m.title.box) && put(x, "\" pencolor=\"0,0,0,0\" penwidth=\"0\" rect=\"0,0,") && x->append_int(l.box_w) &&
         x->push_back(',') && x->append_int(l.box_h) && put(x, "\"/>\n </item>\n");
  }
  ok = ok && put(x, " <item type=\"QGraphicsTextItem\" z-index=\"1\">\n  <position") && put_attr_int(x, "x", margin_x) && put_attr_int(x, "y", top) &&
       put(x, ">\n   <transform>1,0,0,0,1,0,0,0,1</transform>\n  </position>\n  <content font=\"Liberation Sans\"") &&
       put_attr_int(x, "font-pixel-size", px) && put(x, " font-italic=\"0\" font-underline=\"0\"") &&
       put_attr_int(x, "font-weight", m.title.bold ? 700 : 400) && put(x, " font-color=\"") && append_title_color(x, m.title.color) &&
       put(x, "\" font-outline=\"0\" font-outline-color=\"0,0,0,255\" shadow=\"0;#64000000;3;3;3\" typewriter=\"0;2;1;0;0\"") &&
       put_attr_int(x, "alignment", qt_align) && put_attr_int(x, "box-width", box_w) && put_attr_int(x, "box-height", block) &&
       put(x, " line-spacing=\"0\">") && put_escaped(x, m.text.view()) && put(x, "</content>\n </item>\n");
  ok = ok && put(x, " <startviewport rect=\"0,0,") && x->append_int(w) && x->push_back(',') && x->append_int(h) && put(x, "\"/>\n <endviewport rect=\"0,0,") &&
       x->append_int(w) && x->push_back(',') && x->append_int(h) && put(x, "\"/>\n <background color=\"0,0,0,0\"/>\n</kdenlivetitle>\n");
  return ok;
}

bool Exporter::write_producer(const MediaItem& m, StringView id, uint32_t bin_id, int64_t length, int variant, uint16_t speed) {
  String* o = o_;
  constexpr StringView in2 = "  ";
  const bool file = m.kind == MediaKind::Video || m.kind == MediaKind::Audio || m.kind == MediaKind::Picture;
  String path(a_);
  if (file && !relative_path(m.path.view(), &path)) return false;
  const bool warp = speed != 100 && file && m.kind != MediaKind::Picture;
  const int64_t warped = warp ? length * 100 / speed : length;
  bool ok = put(o, m.kind == MediaKind::Video || m.kind == MediaKind::Audio ? (warp ? " <producer" : " <chain") : " <producer") && put_attr(o, "id", id) &&
            put_attr_int(o, "in", 0) && put_attr_int(o, "out", warped - 1) && put(o, ">\n") && prop_int(o, in2, "length", warped) &&
            prop(o, in2, "eof", "pause");
  if (!ok) return false;
  int clip_type = kClipAV;
  switch (m.kind) {
    case MediaKind::Video:
    case MediaKind::Audio: {
      clip_type = m.has_video && m.has_audio ? kClipAV : m.has_video ? kClipVideo : kClipAudio;
      if (warp) {
        String resource(a_);
        ok = append_decimal(&resource, speed / 100.0, 2) && resource.push_back(':') && resource.append(path.view()) &&
             prop(o, in2, "resource", resource.view()) && prop(o, in2, "mlt_service", "timewarp") && prop_decimal(o, in2, "warp_speed", speed / 100.0, 2) &&
             prop(o, in2, "warp_resource", path.view()) && prop_int(o, in2, "warp_pitch", 0) && prop(o, in2, "warp_service", "avformat-novalidate");
      } else {
        ok = prop(o, in2, "resource", path.view()) && prop(o, in2, "mlt_service", "avformat-novalidate");
      }
      ok = ok && prop(o, in2, "seekable", "1") && prop_int(o, in2, "audio_index", m.has_audio ? (m.has_video ? 1 : 0) : -1) &&
           prop_int(o, in2, "video_index", m.has_video ? 0 : -1);
      if (ok && m.has_video && m.width && m.height)
        ok = prop_int(o, in2, "meta.media.width", m.width) && prop_int(o, in2, "meta.media.height", m.height);
      break;
    }
    case MediaKind::Picture:
      clip_type = kClipImage;
      ok = prop(o, in2, "resource", path.view()) && prop(o, in2, "mlt_service", "qimage") && prop_int(o, in2, "ttl", 25) &&
           prop_int(o, in2, "aspect_ratio", 1) && prop_int(o, in2, "seekable", 1);
      if (ok && m.width && m.height) ok = prop_int(o, in2, "meta.media.width", m.width) && prop_int(o, in2, "meta.media.height", m.height);
      break;
    case MediaKind::Color: {
      clip_type = kClipColor;
      String color(a_);
      ok = append_mlt_color(&color, m.color) && prop(o, in2, "resource", color.view()) && prop(o, in2, "mlt_service", "color") &&
           prop(o, in2, "mlt_image_format", "rgba") && prop_int(o, in2, "aspect_ratio", 1);
      break;
    }
    case MediaKind::Title: {
      clip_type = kClipText;
      String data(a_);
      ok = write_title_xml(m, &data) && prop(o, in2, "mlt_service", "kdenlivetitle") && prop(o, in2, "xmldata", data.view()) &&
           prop_int(o, in2, "force_reload", 0) && prop_int(o, in2, "progressive", 1);
      break;
    }
  }
  ok = ok && prop(o, in2, "kdenlive:clipname", m.name.view()) && prop_int(o, in2, "kdenlive:clip_type", clip_type) &&
       prop_int(o, in2, "kdenlive:id", bin_id) && prop_int(o, in2, "kdenlive:folderid", -1) && prop_int(o, in2, "kdenlive:duration", length);
  if (ok && variant == 1 && m.has_audio) ok = prop_int(o, in2, "set.test_audio", 1);
  if (ok && variant == 2 && m.has_video) ok = prop_int(o, in2, "set.test_image", 1);
  if (ok && variant == 3) ok = prop_int(o, in2, "set.test_audio", 1) && (!m.has_video || prop_int(o, in2, "set.test_image", 1));
  return ok && put(o, m.kind == MediaKind::Video || m.kind == MediaKind::Audio ? (warp ? " </producer>\n" : " </chain>\n") : " </producer>\n");
}

bool Exporter::clip_sound(const Clip& c) const {
  const MediaItem* m = p_.find_media(c.media);
  return m && m->has_audio && !c.muted;
}

// Which playlist each clip of a track goes in: a clip that mixes from the one before it must be in the other playlist, so a run of
// mixes alternates. Each run starts in the playlist that lets most of its wipes run the right way: Kdenlive's mix runs from the clip
// in playlist 0 to the one in playlist 1, and is reversed for the other way round, which mirrors a wipe.
void Exporter::assign_layers(const Track& t) {
  layer_.clear();
  const uint64_t n = t.clips.count();
  uint64_t i = 0;
  while (i < n) {
    uint64_t end = i + 1;
    while (end < n && t.clips[end].transition_frames > 0 && t.clips[end - 1].end() == t.clips[end].position) ++end;
    // Clips i .. end-1 form a run; clip k (k > i) mixes from k-1. Count the wipes that come out right with the run starting in 0.
    uint32_t right0 = 0, wipes = 0;
    for (uint64_t k = i + 1; k < end; ++k) {
      if (t.clips[k].transition == TransitionKind::Dissolve) continue;
      ++wipes;
      right0 += ((k - i) & 1) == wanted_layer(t.clips[k].transition);
    }
    const uint8_t start = right0 * 2 >= wipes ? 0 : 1;
    for (uint64_t k = i; k < end; ++k) {
      const uint8_t layer = static_cast<uint8_t>((start + (k - i)) & 1);
      if (!layer_.push_back(layer)) return;
      if (k > i && t.clips[k].transition != TransitionKind::Dissolve && layer != wanted_layer(t.clips[k].transition)) ++mirrored_wipes_;
    }
    i = end;
  }
}

bool Exporter::write_entry(const Clip& c, int64_t cut_length, uint32_t mi, bool audio, bool muted_variant, bool lead_in) {
  String* o = o_;
  const MediaItem& m = p_.media_at(mi);
  constexpr StringView in3 = "   ";
  String id(a_);
  const bool file = m.kind == MediaKind::Video || m.kind == MediaKind::Audio;
  const uint16_t speed = file ? c.speed : 100;
  if (!producer_id(&id, mi, muted_variant ? 3 : audio ? 2 : 1, speed)) return false;
  // The producer's frames: those of the media, slowed down or sped up when it is a timewarp one.
  const int64_t in = speed == 100 ? c.in : c.in * 100 / speed;
  const int64_t out = in + c.length - 1;
  // (fades end where the clip is cut, not where it ends under the next clip's mix)
  const int64_t cut_out = in + cut_length - 1;
  bool ok = put(o, "  <entry") && put_attr(o, "producer", id.view()) && put_attr_int(o, "in", in) && put_attr_int(o, "out", out) && put(o, ">\n") &&
            prop_int(o, in3, "kdenlive:id", mi + 2);
  if (!ok) return false;
  const Effects& fx = c.fx;
  const ProjectSettings& s = p_.settings();
  if (!audio) {
    if (fx.scale != 100 || fx.offset_x != 0 || fx.offset_y != 0 || fx.opacity != 100) {
      // The frame scaled about its middle and moved (MLT takes fractions of pixels here; the editor rounds when it draws).
      const double w = static_cast<double>(s.width) * fx.scale / 100, h = static_cast<double>(s.height) * fx.scale / 100;
      const double x = (s.width - w) / 2 + static_cast<double>(fx.offset_x) * s.width / 100, y = (s.height - h) / 2 + static_cast<double>(fx.offset_y) * s.height / 100;
      String rect(a_);
      ok = append_decimal(&rect, x, 3) && rect.push_back(' ') && append_decimal(&rect, y, 3) && rect.push_back(' ') && append_decimal(&rect, w, 3) &&
           rect.push_back(' ') && append_decimal(&rect, h, 3) && rect.push_back(' ') && append_decimal(&rect, fx.opacity / 100.0, 6) && put(o, "   <filter>\n") &&
           prop(o, "    ", "rotate_center", "1") && prop(o, "    ", "mlt_service", "qtblend") && prop(o, "    ", "kdenlive_id", "qtblend") &&
           prop(o, "    ", "rect", rect.view()) && prop(o, "    ", "rotation", "0") && prop(o, "    ", "compositing", "0") &&
           prop(o, "    ", "distort", "0") && prop(o, "    ", "kdenlive:collapsed", "0") && put(o, "   </filter>\n");
    }
    if (ok && (fx.brightness != 0 || fx.contrast != 0 || fx.saturation != 100)) {
      EqSettings e = eq_from_editor(fx.brightness, fx.contrast, fx.saturation);
      // (the eq's limits; the editor goes further only with a steep contrast and more saturation together)
      e.saturation = e.saturation > 3 ? 3 : e.saturation;
      e.brightness = e.brightness < -1 ? -1 : e.brightness > 1 ? 1 : e.brightness;
      ok = put(o, "   <filter>\n") && prop(o, "    ", "mlt_service", "avfilter.eq") && prop(o, "    ", "kdenlive_id", "avfilter.eq") &&
           prop_decimal(o, "    ", "av.brightness", e.brightness, 4) && prop_decimal(o, "    ", "av.contrast", e.contrast, 4) &&
           prop_decimal(o, "    ", "av.saturation", e.saturation, 4) && prop(o, "    ", "av.gamma", "1") && prop(o, "    ", "kdenlive:collapsed", "0") &&
           put(o, "   </filter>\n");
    }
    if (ok && fx.fade_in > 0) {
      ok = put(o, "   <filter") && put_attr_int(o, "in", in) && put_attr_int(o, "out", in + fx.fade_in - 1) && put(o, ">\n") &&
           prop(o, "    ", "mlt_service", "brightness") && prop(o, "    ", "kdenlive_id", "fade_from_black") && prop(o, "    ", "start", "0") &&
           prop(o, "    ", "level", "1") && prop(o, "    ", "alpha", "0=0;-1=1") && put(o, "   </filter>\n");
    }
    if (ok && lead_in) {
      // A transition over the tracks below: Kdenlive fades the clip in over them (a wipe there becomes a dissolve); the mark tells
      // the editor what it was. It goes as a mix does, to (n - 1) / (n + 1) on its last frame (then the clip shows whole).
      ok = put(o, "   <filter") && put_attr_int(o, "in", in) && put_attr_int(o, "out", in + c.transition_frames - 1) && put(o, ">\n") &&
           prop(o, "    ", "mlt_service", "brightness") && prop(o, "    ", "kdenlive_id", "fade_from_black") && prop(o, "    ", "start", "0") &&
           prop(o, "    ", "level", "1") && put(o, "    <property name=\"alpha\">0=0;-1=") &&
           append_decimal(o, c.transition_frames > 1 ? static_cast<double>(c.transition_frames - 1) / (c.transition_frames + 1) : 0, 6) &&
           put(o, "</property>\n") && prop(o, "    ", "tcos:transition", transition_name_of(c.transition)) && put(o, "   </filter>\n");
    }
    if (ok && fx.fade_out > 0) {
      ok = put(o, "   <filter") && put_attr_int(o, "in", cut_out - fx.fade_out + 1) && put_attr_int(o, "out", cut_out) && put(o, ">\n") &&
           prop(o, "    ", "mlt_service", "brightness") && prop(o, "    ", "kdenlive_id", "fade_to_black") && prop(o, "    ", "start", "1") &&
           prop(o, "    ", "level", "1") && prop(o, "    ", "alpha", "0=1;-1=0") && put(o, "   </filter>\n");
    }
  } else {
    if (fx.volume != 100) {
      const double db = fx.volume == 0 ? -100.0 : 20 * log10(fx.volume / 100.0);
      ok = put(o, "   <filter>\n") && prop(o, "    ", "window", "75") && prop(o, "    ", "max_gain", "20dB") && prop(o, "    ", "mlt_service", "volume") &&
           prop(o, "    ", "kdenlive_id", "volume") && prop_decimal(o, "    ", "level", db, 4) && prop(o, "    ", "kdenlive:collapsed", "0") &&
           put(o, "   </filter>\n");
    }
    // A transition over the tracks below (no clip before it to mix from) brings the sound in like a fade, to (n - 1) / (n + 1) on its
    // last frame as a mix goes (then all of it); the mark tells the editor it was one.
    if (ok && lead_in) {
      ok = put(o, "   <filter") && put_attr_int(o, "in", in) && put_attr_int(o, "out", in + c.transition_frames - 1) && put(o, ">\n") &&
           prop(o, "    ", "window", "75") && prop(o, "    ", "max_gain", "20dB") && prop(o, "    ", "mlt_service", "volume") &&
           prop(o, "    ", "kdenlive_id", "fadein") && prop(o, "    ", "gain", "0") && put(o, "    <property name=\"end\">") &&
           append_decimal(o, c.transition_frames > 1 ? static_cast<double>(c.transition_frames - 1) / (c.transition_frames + 1) : 0, 6) &&
           put(o, "</property>\n") && prop(o, "    ", "tcos:transition", transition_name_of(c.transition)) && put(o, "   </filter>\n");
    }
    if (ok && fx.fade_in > 0) {
      ok = put(o, "   <filter") && put_attr_int(o, "in", in) && put_attr_int(o, "out", in + fx.fade_in - 1) && put(o, ">\n") &&
           prop(o, "    ", "window", "75") && prop(o, "    ", "max_gain", "20dB") && prop(o, "    ", "mlt_service", "volume") &&
           prop(o, "    ", "kdenlive_id", "fadein") && prop(o, "    ", "gain", "0") && prop(o, "    ", "end", "1") && put(o, "   </filter>\n");
    }
    if (ok && fx.fade_out > 0) {
      ok = put(o, "   <filter") && put_attr_int(o, "in", cut_out - fx.fade_out + 1) && put_attr_int(o, "out", cut_out) && put(o, ">\n") &&
           prop(o, "    ", "window", "75") && prop(o, "    ", "max_gain", "20dB") && prop(o, "    ", "mlt_service", "volume") &&
           prop(o, "    ", "kdenlive_id", "fadeout") && prop(o, "    ", "gain", "1") && prop(o, "    ", "end", "0") && put(o, "   </filter>\n");
    }
  }
  return ok && put(o, "  </entry>\n");
}

bool Exporter::write_playlist(uint32_t index, const OutTrack& t, uint8_t layer) {
  String* o = o_;
  const Track& track = p_.track(t.source);
  bool ok = put(o, " <playlist id=\"playlist") && o->append_uint(index * 2 + layer) && put(o, "\">\n") &&
            (!t.audio || prop_int(o, "  ", "kdenlive:audio_track", 1));
  int64_t at = 0;
  for (uint64_t k = 0; ok && k < track.clips.count(); ++k) {
    if (layer_[k] != layer) continue;
    const Clip& c = track.clips[k];
    if (t.audio && t.companion && !clip_sound(c)) continue;
    // In a mix the clip before goes on under the incoming one for the length of the transition (as far as its media reaches).
    Clip shown = c;
    const bool mixes_next = k + 1 < track.clips.count() && track.clips[k + 1].transition_frames > 0 && track.clips[k + 1].position == c.end() &&
                            (!t.companion || clip_sound(track.clips[k + 1]));
    if (mixes_next) {
      const MediaItem* m = p_.find_media(c.media);
      int64_t extra = track.clips[k + 1].transition_frames;
      if (m) {
        const int64_t available = p_.available_frames(*m, c.in);
        if (available != INT64_MAX) {
          const int64_t longest = available * 100 / c.speed;
          if (c.length + extra > longest) {
            extra = longest > c.length ? longest - c.length : 0;
            ++short_mixes_;
          }
        }
      }
      shown.length += extra;
    }
    if (shown.position > at && !(put(o, "  <blank") && put_attr_int(o, "length", shown.position - at) && put(o, "/>\n"))) return false;
    const bool lead_in = c.transition_frames > 0 && (k == 0 || track.clips[k - 1].end() != c.position);
    const uint32_t mi = media_index(c.media);
    if (mi == UINT32_MAX) continue;
    const bool muted_variant = t.audio && !t.companion && c.muted;
    ok = write_entry(shown, c.length, mi, t.audio, muted_variant, lead_in);
    at = shown.end();
  }
  return ok && put(o, " </playlist>\n");
}

bool Exporter::write_track_tractor(uint32_t index, const OutTrack& t) {
  String* o = o_;
  const Track& track = p_.track(t.source);
  String name(a_);
  if (!name.append(track.name.view()) || (t.companion && !name.append(" sound"))) return false;
  bool ok = put(o, " <tractor id=\"tractor") && o->append_uint(index) && put(o, "\"") && put_attr_int(o, "in", 0) &&
            put_attr_int(o, "out", duration_ - 1) && put(o, ">\n") && prop(o, "  ", "kdenlive:track_name", name.view()) &&
            prop_int(o, "  ", "kdenlive:trackheight", 61) && prop_int(o, "  ", "kdenlive:timeline_active", 1) && prop_int(o, "  ", "kdenlive:collapsed", 0) &&
            prop_int(o, "  ", "kdenlive:thumbs_format", 0) && (!t.audio || prop_int(o, "  ", "kdenlive:audio_track", 1)) &&
            (!(track.locked && !t.companion) || prop_int(o, "  ", "kdenlive:locked_track", 1)) && (!t.audio || prop_int(o, "  ", "kdenlive:audio_rec", 0));
  for (uint8_t layer = 0; ok && layer < 2; ++layer)
    ok = put(o, "  <track hide=\"") && put(o, t.audio ? "video" : "audio") && put(o, "\" producer=\"playlist") && o->append_uint(index * 2 + layer) &&
         put(o, "\"/>\n");
  // The mixes.
  for (uint64_t k = 1; ok && k < track.clips.count(); ++k) {
    const Clip& c = track.clips[k];
    if (c.transition_frames <= 0 || track.clips[k - 1].end() != c.position) continue;
    if (t.companion && (!clip_sound(c) || !clip_sound(track.clips[k - 1]))) continue;
    const bool reverse = layer_[k] == 0;
    // (Kdenlive's mix ends where the clip before it does, one past its last frame: MLT plays it to there)
    ok = put(o, "  <transition") && put_attr_int(o, "in", c.position) && put_attr_int(o, "out", c.position + c.transition_frames) && put(o, ">\n") &&
         prop_int(o, "   ", "a_track", 0) && prop_int(o, "   ", "b_track", 1) && prop_int(o, "   ", "kdenlive:mixcut", 0) &&
         prop_int(o, "   ", "reverse", reverse ? 1 : 0);
    if (!ok) break;
    if (t.audio) {
      ok = prop(o, "   ", "mlt_service", "mix") && prop(o, "   ", "kdenlive_id", "mix") && prop_int(o, "   ", "start", reverse ? 1 : 0) &&
           prop_int(o, "   ", "end", reverse ? 0 : 1) && prop_int(o, "   ", "accepts_blanks", 1);
    } else {
      String resource(a_);
      if (c.transition != TransitionKind::Dissolve) {
        const bool horizontal = c.transition == TransitionKind::WipeLeft || c.transition == TransitionKind::WipeRight;
        if (!resource.append(horizontal ? kLumaHorizontal : kLumaVertical)) [[unlikely]] return false;
      }
      ok = prop(o, "   ", "mlt_service", "luma") && prop(o, "   ", "kdenlive_id", "luma") && prop(o, "   ", "resource", resource.view()) &&
           prop_int(o, "   ", "softness", 0) && prop_int(o, "   ", "alpha_over", 1) && prop_int(o, "   ", "fix_background_alpha", 1) && prop_int(o, "   ", "invert", 0);
    }
    ok = ok && put(o, "  </transition>\n");
  }
  if (ok && t.audio) {
    // The filters Kdenlive puts on every audio track (its volume and balance controls; switched off until used).
    ok = put(o, "  <filter>\n") && prop(o, "   ", "window", "75") && prop(o, "   ", "max_gain", "20dB") && prop(o, "   ", "mlt_service", "volume") &&
         prop(o, "   ", "internal_added", kInternalAdded) && prop_int(o, "   ", "disable", 1) && put(o, "  </filter>\n") && put(o, "  <filter>\n") &&
         prop(o, "   ", "channel", "-1") && prop(o, "   ", "mlt_service", "panner") && prop(o, "   ", "internal_added", kInternalAdded) &&
         prop(o, "   ", "start", "0.5") && prop_int(o, "   ", "disable", 1) && put(o, "  </filter>\n") && put(o, "  <filter>\n") &&
         prop(o, "   ", "iec_scale", "0") && prop(o, "   ", "mlt_service", "audiolevel") && prop(o, "   ", "dbpeak", "1") &&
         prop(o, "   ", "disable", "1") && put(o, "  </filter>\n");
  }
  return ok && put(o, " </tractor>\n");
}

bool Exporter::make_uuid(String* out, uint32_t salt) const {
  // Made from the project, so that the same project is written the same way (the uuid names the timeline inside the document only).
  uint64_t h1 = 0xcbf29ce484222325ull ^ salt, h2 = 0x84222325cbf29ce4ull + salt;
  auto mix = [&](uint64_t v) {
    h1 = (h1 ^ v) * 0x100000001b3ull;
    h2 = (h2 + v) * 0x9E3779B97F4A7C15ull;
    h2 ^= h2 >> 29;
  };
  mix(p_.settings().width);
  mix(p_.settings().height);
  mix(p_.settings().fps_num);
  mix(p_.media_count());
  for (uint32_t i = 0; i < p_.media_count(); ++i)
    for (const char c : p_.media_at(i).name.view()) mix(static_cast<uint8_t>(c));
  mix(static_cast<uint64_t>(duration_));
  h2 = (h2 & ~0xF000ull) | 0x4000ull;   // (version 4)
  const uint32_t d1 = static_cast<uint32_t>(h1 >> 32), d2 = static_cast<uint32_t>(h1), d3 = static_cast<uint32_t>(h2 >> 32), d4 = static_cast<uint32_t>(h2);
  String hex(a_);
  if (!append_hex8(&hex, d1) || !append_hex8(&hex, d2) || !append_hex8(&hex, d3) || !append_hex8(&hex, d4)) return false;
  const StringView x = hex.view();
  return out->push_back('{') && out->append(x.substr(0, 8)) && out->push_back('-') && out->append(x.substr(8, 4)) && out->push_back('-') &&
         out->append(x.substr(12, 4)) && out->push_back('-') && out->append(x.substr(16, 4)) && out->push_back('-') && out->append(x.substr(20, 12)) &&
         out->push_back('}');
}

Status Exporter::run() {
  String* o = o_;
  const ProjectSettings& s = p_.settings();
  duration_ = p_.duration();
  if (duration_ < 1) duration_ = 1;
  // The bin by id, and how far into each item its clips reach (pictures, colours and titles are written that long).
  if (!longest_.resize(p_.media_count())) [[unlikely]] return Status::OutOfMemory;
  for (uint32_t i = 0; i < p_.media_count(); ++i) {
    longest_[i] = 0;
    if (!media_by_id_.add(hash_number(p_.media_at(i).id), i)) [[unlikely]] return Status::OutOfMemory;
  }
  for (uint32_t t = 0; t < p_.track_count(); ++t)
    for (const Clip& c : p_.track(t).clips) {
      const uint32_t mi = media_index(c.media);
      if (mi != UINT32_MAX && c.in + c.source_frames() > longest_[mi]) longest_[mi] = c.in + c.source_frames();
    }

  // The tracks bottom to top; the sound of the video tracks' clips on audio tracks of their own, between the audio and video ones.
  bool companions_placed = false;
  uint32_t companions = 0;
  for (uint32_t i = p_.track_count(); i-- > 0;) {
    const Track& t = p_.track(i);
    if (t.kind == TrackKind::Video && !companions_placed) {
      companions_placed = true;
      for (uint32_t j = p_.track_count(); j-- > 0;) {
        const Track& v = p_.track(j);
        if (v.kind != TrackKind::Video) continue;
        bool sound = false;
        for (const Clip& c : v.clips) sound |= clip_sound(c);
        if (!sound) continue;
        if (!tracks_.push_back(OutTrack{j, true, true})) [[unlikely]] return Status::OutOfMemory;
        ++companions;
      }
    }
    if (!tracks_.push_back(OutTrack{i, t.kind == TrackKind::Audio, false})) [[unlikely]] return Status::OutOfMemory;
  }
  if (companions) report_.note("The sound of clips on video tracks is written on audio tracks of its own, as Kdenlive keeps it.");

  // The MLT profile it is (Kdenlive checks the document's <profile> only when the properties name one; a name that does not match is
  // passed over for the <profile>, so a size of the editor's own still works).
  String profile_name(a_);
  {
    const bool whole = s.fps_den == 1;
    const uint32_t fps_code = whole ? s.fps_num : s.fps_den == 1001 && s.fps_num == 24000 ? 2398 : s.fps_den == 1001 && s.fps_num == 30000 ? 2997
                                                : s.fps_den == 1001 && s.fps_num == 60000 ? 5994 : 0;
    if (fps_code == 0) report_.note("Kdenlive takes whole frame rates and 23.98, 29.97 and 59.94 only: it warns about this project's rate when it opens it.");
    const StringView base = s.width == 1920 && s.height == 1080 ? StringView("atsc_1080p_") : s.width == 1280 && s.height == 720 ? StringView("atsc_720p_")
                          : s.width == 3840 && s.height == 2160 ? StringView("uhd_2160p_") : StringView("custom_");
    if (!profile_name.append(base) || !profile_name.append_uint(fps_code ? fps_code : s.fps_num)) [[unlikely]] return Status::OutOfMemory;
  }
  String uuid(a_), docid(a_);
  if (!make_uuid(&uuid, 1)) [[unlikely]] return Status::OutOfMemory;
  const uint32_t media = p_.media_count();
  const uint32_t n = static_cast<uint32_t>(tracks_.count());
  const uint32_t sequence_id = n + 1, project_tractor = n + 2;
  const uint32_t sequence_bin_id = media + 2;
  String folder(a_);
  if (!folder.append(folder_)) [[unlikely]] return Status::OutOfMemory;
  if (folder.view().ends_with('/') && folder.size() > 1) {
    String trimmed(a_);
    if (!trimmed.assign(folder.view().first(folder.size() - 1)) || !folder.assign(trimmed.view())) [[unlikely]] return Status::OutOfMemory;
  }

  bool ok = put(o, "<?xml version='1.0' encoding='utf-8'?>\n<mlt LC_NUMERIC=\"C\" producer=\"main_bin\" version=\"7.22.0\"") &&
            put_attr(o, "root", folder.view()) && put(o, ">\n <profile") && put_attr(o, "description", "") &&
            put_attr_int(o, "width", s.width) && put_attr_int(o, "height", s.height) && put_attr_int(o, "progressive", 1) &&
            put_attr_int(o, "sample_aspect_num", 1) && put_attr_int(o, "sample_aspect_den", 1);
  {
    // The display aspect, reduced.
    uint32_t a = s.width, b = s.height;
    while (b) {
      const uint32_t r = a % b;
      a = b;
      b = r;
    }
    // The colour space as MLT's own profiles give it: BT.601 below 720 lines, BT.709 from there. MLT converts every frame to it; with
    // BT.709 in a small project, MLT's colours of BT.601 video come out up to 6 % off the editor's.
    ok = ok && put_attr_int(o, "display_aspect_num", s.width / a) && put_attr_int(o, "display_aspect_den", s.height / a) &&
         put_attr_int(o, "frame_rate_num", s.fps_num) && put_attr_int(o, "frame_rate_den", s.fps_den) && put_attr_int(o, "colorspace", s.height < 720 ? 601 : 709) &&
         put(o, "/>\n");
  }
  // The bin's producers.
  String id(a_);
  for (uint32_t i = 0; ok && i < media; ++i) {
    const MediaItem& m = p_.media_at(i);
    ok = producer_id(&id, i, 0, 100) && write_producer(m, id.view(), i + 2, media_length(m), 0, 100);
  }
  // The timeline's: one for each media item, kind of track and speed that is used.
  struct Use {
    uint32_t media;
    int variant;
    uint16_t speed;
  };
  List<Use> uses(a_);
  Index use_index(a_);
  for (const OutTrack& t : tracks_) {
    for (const Clip& c : p_.track(t.source).clips) {
      if (t.companion && !clip_sound(c)) continue;
      const uint32_t mi = media_index(c.media);
      if (mi == UINT32_MAX) continue;
      const MediaItem& m = p_.media_at(mi);
      const bool file = m.kind == MediaKind::Video || m.kind == MediaKind::Audio;
      const Use u{mi, t.audio ? (!t.companion && c.muted ? 3 : 2) : 1, file ? c.speed : uint16_t{100}};
      const uint64_t hash = hash_number(uint64_t{u.media} << 32 | static_cast<uint64_t>(u.variant) << 16 | u.speed);
      auto same = [&](uint32_t i) { return uses[i].media == u.media && uses[i].variant == u.variant && uses[i].speed == u.speed; };
      if (use_index.find(hash, same) != UINT32_MAX) continue;
      if (!use_index.add(hash, static_cast<uint32_t>(uses.count())) || !uses.push_back(u)) [[unlikely]] return Status::OutOfMemory;
    }
  }
  for (uint64_t i = 0; ok && i < uses.count(); ++i) {
    const Use& u = uses[i];
    const MediaItem& m = p_.media_at(u.media);
    ok = producer_id(&id, u.media, u.variant, u.speed) && write_producer(m, id.view(), u.media + 2, media_length(m), u.variant, u.speed);
  }
  ok = ok && put(o, " <producer id=\"black_track\" in=\"0\"") && put_attr_int(o, "out", duration_ - 1) && put(o, ">\n") &&
       prop(o, "  ", "length", "2147483647") && prop(o, "  ", "eof", "continue") && prop(o, "  ", "resource", "black") &&
       prop(o, "  ", "aspect_ratio", "1") && prop(o, "  ", "mlt_service", "color") && prop(o, "  ", "kdenlive:playlistid", "black_track") &&
       prop(o, "  ", "mlt_image_format", "rgba") && prop(o, "  ", "set.test_audio", "0") && put(o, " </producer>\n");
  if (!ok) [[unlikely]] return Status::OutOfMemory;

  // The tracks.
  for (uint32_t k = 0; k < n; ++k) {
    const OutTrack t = tracks_[k];
    const uint32_t mirrored = mirrored_wipes_;
    assign_layers(p_.track(t.source));
    if (layer_.count() != p_.track(t.source).clips.count()) [[unlikely]] return Status::OutOfMemory;
    if (t.companion) mirrored_wipes_ = mirrored;   // (the companion's mixes are sound: no wipes, counted once with the video track)
    if (!write_playlist(k + 1, t, 0) || !write_playlist(k + 1, t, 1) || !write_track_tractor(k + 1, t)) [[unlikely]] return Status::OutOfMemory;
  }

  // The sequence: the black track, the tracks, and Kdenlive's own compositing of each track over those below.
  String guides(a_);
  ok = guides.push_back('[');
  for (uint32_t g = 0; ok && g < p_.guide_count(); ++g) {
    const Guide& guide = p_.guide(g);
    ok = (g == 0 || guides.push_back(',')) && guides.append("{\"comment\":") && append_json_string(&guides, guide.text.view()) &&
         guides.append(",\"pos\":") && guides.append_int(guide.frame) && guides.append(",\"type\":0}");
  }
  ok = ok && guides.push_back(']');
  ok = ok && put(o, " <tractor id=\"tractor") && o->append_uint(sequence_id) && put(o, "\" in=\"0\"") && put_attr_int(o, "out", duration_ - 1) &&
       put(o, ">\n") && prop(o, "  ", "kdenlive:uuid", uuid.view()) && prop(o, "  ", "kdenlive:clipname", "Sequence 1") &&
       prop_int(o, "  ", "kdenlive:sequenceproperties.hasAudio", 1) && prop_int(o, "  ", "kdenlive:sequenceproperties.hasVideo", 1) &&
       prop_int(o, "  ", "kdenlive:sequenceproperties.activeTrack", 0) && prop_int(o, "  ", "kdenlive:sequenceproperties.tracksCount", n) &&
       prop(o, "  ", "kdenlive:sequenceproperties.documentuuid", uuid.view()) && prop(o, "  ", "kdenlive:sequenceproperties.guides", guides.view()) &&
       prop_int(o, "  ", "kdenlive:sequenceproperties.position", 0) && prop_int(o, "  ", "kdenlive:sequenceproperties.zonein", 0) &&
       prop_int(o, "  ", "kdenlive:sequenceproperties.zoneout", duration_) && prop_int(o, "  ", "kdenlive:sequenceproperties.zoom", 8) &&
       prop_int(o, "  ", "kdenlive:sequenceproperties.verticalzoom", 1) && prop_int(o, "  ", "kdenlive:sequenceproperties.scrollPos", 0) &&
       prop_int(o, "  ", "kdenlive:sequenceproperties.disablepreview", 0) && prop_int(o, "  ", "kdenlive:duration", duration_) &&
       prop_int(o, "  ", "kdenlive:maxduration", duration_) && prop_int(o, "  ", "kdenlive:producer_type", kClipTimeline) &&
       prop_int(o, "  ", "kdenlive:clip_type", kClipTimeline) && prop_int(o, "  ", "kdenlive:id", sequence_bin_id) &&
       prop_int(o, "  ", "kdenlive:folderid", 2) && prop(o, "  ", "kdenlive:clipname", "Sequence 1") && put(o, "  <track producer=\"black_track\"/>\n");
  for (uint32_t k = 0; ok && k < n; ++k) {
    const OutTrack& t = tracks_[k];
    const Track& track = p_.track(t.source);
    const bool off = t.companion ? track.muted || track.hidden : t.audio ? track.muted : track.hidden;
    ok = put(o, "  <track hide=\"") && put(o, off ? "both" : t.audio ? "video" : "audio") && put(o, "\" producer=\"tractor") && o->append_uint(k + 1) &&
         put(o, "\"/>\n");
  }
  for (uint32_t k = 0; ok && k < n; ++k) {
    const OutTrack& t = tracks_[k];
    ok = put(o, "  <transition>\n") && prop_int(o, "   ", "a_track", 0) && prop_int(o, "   ", "b_track", k + 1);
    if (!ok) break;
    if (t.audio) {
      ok = prop(o, "   ", "mlt_service", "mix") && prop(o, "   ", "kdenlive_id", "mix") && prop_int(o, "   ", "always_active", 1) &&
           prop_int(o, "   ", "accepts_blanks", 1) && prop_int(o, "   ", "sum", 1);
    } else {
      ok = prop(o, "   ", "compositing", "0") && prop(o, "   ", "distort", "0") && prop(o, "   ", "rotate_center", "0") &&
           prop(o, "   ", "mlt_service", "qtblend") && prop(o, "   ", "kdenlive_id", "qtblend") && prop_int(o, "   ", "always_active", 1);
    }
    ok = ok && prop(o, "   ", "internal_added", kInternalAdded) && put(o, "  </transition>\n");
  }
  ok = ok && put(o, " </tractor>\n");

  // The bin: the document's properties, its clips and the sequence.
  ok = ok && put(o, " <playlist id=\"main_bin\">\n") && prop(o, "  ", "kdenlive:folder.-1.2", "Sequences") && prop_int(o, "  ", "kdenlive:sequenceFolder", 2) &&
       prop(o, "  ", "kdenlive:docproperties.version", "1.1") && prop(o, "  ", "kdenlive:docproperties.kdenliveversion", "24.12.0") &&
       prop(o, "  ", "kdenlive:docproperties.uuid", uuid.view()) && prop(o, "  ", "kdenlive:docproperties.profile", profile_name.view()) && prop(o, "  ", "kdenlive:docproperties.activetimeline", uuid.view()) &&
       prop(o, "  ", "kdenlive:docproperties.opensequences", uuid.view()) && prop_int(o, "  ", "kdenlive:docproperties.audioChannels", 2) &&
       prop_int(o, "  ", "kdenlive:docproperties.compositing", 1) && prop_int(o, "  ", "kdenlive:docproperties.seekOffset", 30000) &&
       prop(o, "  ", "kdenlive:docproperties.guidesCategories", "[{\"color\":\"#9b59b6\",\"comment\":\"Category 1\",\"index\":0}]") &&
       prop_int(o, "  ", "kdenlive:docproperties.enableproxy", 0) && prop_int(o, "  ", "kdenlive:docproperties.enableTimelineZone", 0) &&
       prop_int(o, "  ", "kdenlive:docproperties.zonein", 0) && prop_int(o, "  ", "kdenlive:docproperties.zoneout", duration_) &&
       prop_int(o, "  ", "xml_retain", 1);
  for (uint32_t i = 0; ok && i < media; ++i) {
    const MediaItem& m = p_.media_at(i);
    ok = put(o, "  <entry producer=\"producer") && o->append_uint(i) && put(o, "\" in=\"0\"") && put_attr_int(o, "out", media_length(m) - 1) && put(o, "/>\n");
  }
  ok = ok && put(o, "  <entry producer=\"tractor") && o->append_uint(sequence_id) && put(o, "\" in=\"0\"") && put_attr_int(o, "out", duration_ - 1) &&
       put(o, "/>\n </playlist>\n");
  // The project's own tractor, around the sequence.
  ok = ok && put(o, " <tractor id=\"tractor") && o->append_uint(project_tractor) && put(o, "\" in=\"0\"") && put_attr_int(o, "out", duration_ - 1) &&
       put(o, ">\n") && prop_int(o, "  ", "kdenlive:projectTractor", 1) && put(o, "  <track producer=\"tractor") && o->append_uint(sequence_id) &&
       put(o, "\" in=\"0\"") && put_attr_int(o, "out", duration_ - 1) && put(o, "/>\n </tractor>\n</mlt>\n");
  if (!ok) [[unlikely]] return Status::OutOfMemory;

  if (mirrored_wipes_) report_.note("Wipes between clips that follow each other closely run the other way in Kdenlive (its mixes alternate direction).");
  if (short_mixes_) report_.note("Mixes where the clip before has too little media left are shorter in Kdenlive.");
  for (uint32_t t = 0; t < p_.track_count(); ++t) {
    const Track& track = p_.track(t);
    for (uint64_t k = 0; k < track.clips.count(); ++k) {
      const Clip& c = track.clips[k];
      if (c.transition_frames > 0 && c.transition != TransitionKind::Dissolve && track.kind == TrackKind::Video &&
          (k == 0 || track.clips[k - 1].end() != c.position))
        report_.note("Wipes over the tracks below show as dissolves in Kdenlive.");
      if (c.fx.brightness != 0 || c.fx.contrast != 0 || c.fx.saturation != 100) {
        const EqSettings e = eq_from_editor(c.fx.brightness, c.fx.contrast, c.fx.saturation);
        if (e.saturation > 3) report_.note("Saturation times a steep contrast goes beyond Kdenlive's Video Equalizer (300%): those clips come out less colourful.");
        if (e.brightness < -1 || e.brightness > 1) report_.note("Brightness with this contrast goes beyond Kdenlive's Video Equalizer: those clips come out less bright or dark.");
      }
    }
    if (track.kind == TrackKind::Video && track.muted) report_.note("Video tracks with their sound off are written with the sound track off.");
  }
  return Status::Ok;
}

}  // namespace

// ===================================================================================================================================

void Report::note(StringView what) {
  for (Line& l : lines_)
    if (l.text.view().equals(what)) {
      ++l.times;
      return;
    }
  if (lines_.count() >= kMaxLines) return;
  Line l(allocator_);
  if (!l.text.assign(what)) return;
  static_cast<void>(lines_.push_back(static_cast<Line&&>(l)));
}

bool Report::line(uint32_t index, String* out) const {
  out->clear();
  if (index >= lines_.count()) return false;
  const Line& l = lines_[index];
  if (!out->append(l.text.view())) return false;
  return l.times < 2 || (out->append(" (") && out->append_uint(l.times) && out->append(" times)"));
}

bool Report::text(String* out) const {
  out->clear();
  String one(allocator_);
  for (uint32_t i = 0; i < lines_.count(); ++i)
    if (!line(i, &one) || !out->append(one.view()) || !out->push_back('\n')) return false;
  return true;
}

bool is_project_name(StringView name) {
  const uint64_t dot = name.rfind('.');
  if (dot == StringView::npos) return false;
  const StringView ext = name.substr(dot + 1);
  return ext.equals_ignore_case("kdenlive") || ext.equals_ignore_case("mlt");
}

Status read(StringView document, StringView document_folder, const MediaServices* services, Project* out, Report* report) {
  allocators::IAllocator& a = out->allocator();
  Document doc(a);
  Status s = read_document(document, doc, a);
  if (s != Status::Ok) [[unlikely]] {
    static_cast<void>(out->reset());
    return s;
  }
  Importer importer(doc, document_folder, services, *out, *report);
  s = importer.run();
  if (s != Status::Ok) [[unlikely]] {
    out->end_group();
    static_cast<void>(out->reset());
    return s;
  }
  return Status::Ok;
}

Status write(const Project& project, StringView document_folder, String* out, Report* report) {
  out->clear();
  Exporter exporter(project, document_folder, out, *report);
  return exporter.run();
}

}  // namespace videoedit::kdenlive
