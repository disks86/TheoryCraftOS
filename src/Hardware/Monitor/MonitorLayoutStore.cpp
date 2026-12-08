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

#include "Hardware/Monitor/MonitorLayoutStore.hpp"
#include "Utility/Crc32.hpp"

namespace hardware {

namespace {

constexpr int32_t kMaxPlace = 1 << 20;            // a place further out than this is not a layout (the desktop is at most 16 M pixels)
constexpr uint32_t kMaxSide = 16384;
constexpr uint32_t kMaxRefresh = 1000000;         // 1000 Hz

// Fills a fixed buffer; every write is checked, and the text is NUL-terminated once it is done.
class FixedText {
 public:
  explicit FixedText(ArrayView<char> out) : out_(out) {}
  void put(char c) {
    if (size_ + 1 < out_.size()) out_[size_++] = c;
    else ok_ = false;
  }
  void put(StringView text) {
    for (char c : text) put(c);
  }
  void put_hex(uint32_t value, uint32_t digits) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (uint32_t i = digits; i > 0; --i) put(kHex[(value >> ((i - 1) * 4)) & 0xF]);
  }
  // (only letters, digits, '.', '-' and '_': the text goes between spaces and '=' signs)
  void put_name(StringView text) {
    for (char c : text) put(name_char(c) ? c : '_');
  }
  bool finish() {
    if (out_.empty()) return false;
    out_[size_ < out_.size() ? size_ : out_.size() - 1] = '\0';
    return ok_;
  }
  static bool name_char(char c) {
    return (c >= 'A' && c <= 'Z') | (c >= 'a' && c <= 'z') | (c >= '0' && c <= '9') | (c == '.') | (c == '-') | (c == '_');
  }

 private:
  ArrayView<char> out_;
  uint64_t size_ = 0;
  bool ok_ = true;
};

StringView c_text(const char* text, uint64_t capacity) {
  uint64_t n = 0;
  while (n < capacity && text[n]) ++n;
  return StringView(text, n);
}

bool append_hex(String* out, uint32_t value) {
  char digits[8];
  static constexpr char kHex[] = "0123456789ABCDEF";
  for (uint32_t i = 0; i < 8; ++i) digits[i] = kHex[(value >> ((7 - i) * 4)) & 0xF];
  return out->append(StringView(digits, 8));
}

bool parse_hex32(StringView text, uint32_t* out) {
  if (text.size() != 8) [[unlikely]] return false;
  uint32_t v = 0;
  for (char c : text) {
    const uint32_t d = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t(c - 'A') < 6 ? uint32_t(c - 'A') + 10 : 16;
    if (d > 15) [[unlikely]] return false;
    v = (v << 4) | d;
  }
  *out = v;
  return true;
}

bool parse_bounded(StringView text, uint64_t min, uint64_t max, uint32_t* out) {
  uint64_t v = 0;
  if (!text.parse_uint(&v) || v < min || v > max) [[unlikely]] return false;
  *out = static_cast<uint32_t>(v);
  return true;
}

bool parse_place(StringView text, int32_t* out) {
  const bool negative = text.starts_with('-');
  uint64_t v = 0;
  if (!(negative ? text.without_prefix(1) : text).parse_uint(&v) || v > uint64_t{kMaxPlace}) [[unlikely]] return false;
  *out = negative ? -static_cast<int32_t>(v) : static_cast<int32_t>(v);
  return true;
}

bool copy_name(StringView text, ArrayView<char> out, bool allow_empty) {
  if ((text.empty() && !allow_empty) || text.size() >= out.size()) [[unlikely]] return false;
  for (char c : text)
    if (!FixedText::name_char(c)) [[unlikely]] return false;
  return text.copy_to(out);
}

// One "m ..." line. Every field must be there once.
bool parse_monitor(StringView line, SavedMonitor* m) {
  enum : uint32_t { kId = 1, kPort = 2, kX = 4, kY = 8, kW = 16, kH = 32, kHz = 64, kScale = 128, kRot = 256, kPrimary = 512, kAll = 1023 };
  uint32_t seen = 0;
  if (line.empty() || line.ends_with(' ') || line.contains(StringView("  "))) [[unlikely]] return false;   // (an empty field)
  StringView token;
  while (line.next_token(' ', &token)) {
    StringView name, value;
    if (!token.split_once('=', &name, &value)) [[unlikely]] return false;
    uint32_t bit = 0, number = 0;
    bool ok = false;
    if (name == "id") { bit = kId; ok = copy_name(value, ArrayView<char>(m->identity), false); }
    else if (name == "port") { bit = kPort; ok = copy_name(value, ArrayView<char>(m->port), true); }
    else if (name == "x") { bit = kX; ok = parse_place(value, &m->x); }
    else if (name == "y") { bit = kY; ok = parse_place(value, &m->y); }
    else if (name == "w") { bit = kW; ok = parse_bounded(value, 1, kMaxSide, &m->width); }
    else if (name == "h") { bit = kH; ok = parse_bounded(value, 1, kMaxSide, &m->height); }
    else if (name == "hz") { bit = kHz; ok = parse_bounded(value, 0, kMaxRefresh, &m->refresh_millihz); }
    else if (name == "scale") { bit = kScale; ok = parse_bounded(value, 100, 400, &m->scale_percent); }
    else if (name == "rot") {
      bit = kRot;
      ok = parse_bounded(value, 0, 270, &number) && number % 90 == 0 && rotation_from_degrees(static_cast<int32_t>(number), &m->rotation);
    } else if (name == "primary") {
      bit = kPrimary;
      ok = parse_bounded(value, 0, 1, &number);
      m->primary = number == 1;
    }
    if (!ok || (seen & bit)) [[unlikely]] return false;   // (an unknown name has bit 0 and ok false)
    seen |= bit;
  }
  return seen == kAll;
}

}  // namespace

bool monitor_identity(const Monitor& monitor, ArrayView<char> out) {
  FixedText text{out};
  if (const EdidInfo* e = monitor.edid()) {
    text.put_name(c_text(e->manufacturer, sizeof e->manufacturer));
    text.put('.');
    text.put_hex(e->product_code, 4);
    text.put('.');
    text.put_hex(e->serial_number, 8);
    text.put('.');
    const StringView serial = c_text(e->serial_text, sizeof e->serial_text);
    text.put_hex(crc32(serial.bytes()), 8);
  } else {
    text.put("port.");
    const StringView port = c_text(monitor.connector_name(), 64);
    if (port.empty()) {
      char number[12];
      FixedText id{ArrayView<char>(number)};
      id.put("id");
      id.put_hex(monitor.id(), 8);
      (void)id.finish();
      text.put(c_text(number, sizeof number));
    } else {
      text.put_name(port);
    }
  }
  return text.finish();
}

bool encode_monitor_layout(const SystemMonitors& monitors, String* out) {
  out->clear();
  bool ok = out->append(kMonitorLayoutHeader) && out->push_back('\n');
  const MonitorLayout& layout = monitors.layout();
  for (uint32_t i = 0; i < layout.count() && ok; ++i) {
    const MonitorSlot& s = layout.at(i);
    const Monitor* m = monitors.find(s.id);
    if (!m) continue;
    char identity[sizeof SavedMonitor::identity], port[sizeof SavedMonitor::port];
    if (!monitor_identity(*m, ArrayView<char>(identity))) [[unlikely]] continue;   // (cannot be told apart: not kept)
    FixedText p{ArrayView<char>(port)};
    p.put_name(c_text(m->connector_name(), 64));
    (void)p.finish();      // (a port name too long is cut: it only breaks ties between identical monitors)
    ok = out->append("m id=") && out->append(c_text(identity, sizeof identity)) && out->append(" port=") && out->append(c_text(port, sizeof port)) &&
         out->append(" x=") && out->append_int(s.rect.x) && out->append(" y=") && out->append_int(s.rect.y) &&
         out->append(" w=") && out->append_uint(s.physical_width) && out->append(" h=") && out->append_uint(s.physical_height) &&
         out->append(" hz=") && out->append_uint(m->current_mode().refresh_millihz) && out->append(" scale=") && out->append_uint(s.scale_percent) &&
         out->append(" rot=") && out->append_uint(rotation_degrees(s.rotation)) && out->append(" primary=") && out->append_uint(s.primary ? 1 : 0) &&
         out->push_back('\n');
  }
  const uint32_t check = crc32(out->view().bytes());
  return ok && out->append("crc=") && append_hex(out, check) && out->push_back('\n');
}

LayoutParse parse_monitor_layout(StringView text, SavedLayout* out) {
  out->count = 0;
  text = text.trimmed();
  if (text.empty()) return LayoutParse::Empty;
  // The checksum line is the last; it covers everything before it, its newline included.
  const uint64_t last = text.rfind('\n');
  if (last == StringView::npos) [[unlikely]] return LayoutParse::Damaged;
  const StringView body = text.first(last + 1), check_line = text.substr(last + 1);
  uint32_t check = 0;
  if (!check_line.starts_with("crc=") || !parse_hex32(check_line.without_prefix(4), &check) || crc32(body.bytes()) != check) [[unlikely]]
    return LayoutParse::Damaged;
  StringView rest = body, line;
  if (!rest.next_token('\n', &line) || line != StringView(kMonitorLayoutHeader)) [[unlikely]] return LayoutParse::Damaged;
  while (rest.next_token('\n', &line)) {
    if (!line.starts_with("m ") || out->count >= MonitorLayout::kMaxMonitors) [[unlikely]] {
      out->count = 0;
      return LayoutParse::Damaged;
    }
    SavedMonitor m;
    if (!parse_monitor(line.without_prefix(2), &m)) [[unlikely]] {
      out->count = 0;
      return LayoutParse::Damaged;
    }
    for (uint32_t i = 0; i < out->count; ++i)   // (the same monitor twice: not a layout this code wrote)
      if (c_text(out->monitors[i].identity, sizeof m.identity) == c_text(m.identity, sizeof m.identity) &&
          c_text(out->monitors[i].port, sizeof m.port) == c_text(m.port, sizeof m.port)) [[unlikely]] {
        out->count = 0;
        return LayoutParse::Damaged;
      }
    out->monitors[out->count++] = m;
  }
  return LayoutParse::Ok;
}

LayoutRestore restore_monitor_layout(SystemMonitors& monitors, StringView text) {
  LayoutRestore result;
  SavedLayout saved;
  const LayoutParse parsed = parse_monitor_layout(text, &saved);
  if (parsed == LayoutParse::Damaged) {
    result.status = LayoutRestore::Status::Damaged;
    return result;
  }
  MonitorLayout& layout = monitors.layout();
  // Which saved monitor each one in the layout is: the same identity, and among identical monitors (no serial numbers) the one on the same port.
  int32_t match[MonitorLayout::kMaxMonitors];
  bool taken[MonitorLayout::kMaxMonitors] = {};
  const uint32_t count = layout.count();
  for (uint32_t i = 0; i < count; ++i) {
    match[i] = -1;
    const Monitor* m = monitors.find(layout.at(i).id);
    char identity[sizeof SavedMonitor::identity];
    if (!m || !monitor_identity(*m, ArrayView<char>(identity))) continue;
    const StringView who = c_text(identity, sizeof identity);
    char port[sizeof SavedMonitor::port];
    FixedText p{ArrayView<char>(port)};
    p.put_name(c_text(m->connector_name(), 64));
    (void)p.finish();
    const StringView where = c_text(port, sizeof port);
    for (uint32_t k = 0; k < saved.count; ++k) {
      if (taken[k] || c_text(saved.monitors[k].identity, sizeof identity) != who) continue;
      if (match[i] < 0 || c_text(saved.monitors[k].port, sizeof port) == where) match[i] = static_cast<int32_t>(k);
    }
    if (match[i] >= 0) {
      taken[match[i]] = true;
      ++result.matched;
    }
  }
  if (result.matched == 0) return result;   // NoMatch: nothing changed

  // Each monitor's own settings: the mode first (a built-in panel's rotation follows its mode, and is then set as saved), then the rate, the
  // rotation and the scale (which scales fit depends on the rotation).
  bool all_enabled_matched = true;
  for (uint32_t i = 0; i < count; ++i) {
    const MonitorSlot slot = layout.at(i);
    if (match[i] < 0) {
      all_enabled_matched = all_enabled_matched && !slot.enabled;
      continue;
    }
    const SavedMonitor& s = saved.monitors[match[i]];
    const uint32_t id = slot.id;
    if ((s.width != slot.physical_width || s.height != slot.physical_height) && !monitors.set_resolution(id, s.width, s.height)) ++result.refused;
    const Monitor* m = monitors.find(id);
    if (s.refresh_millihz && m && monitors.can_set_refresh(id) && m->current_mode().refresh_millihz != s.refresh_millihz &&
        !monitors.set_refresh(id, s.refresh_millihz))
      ++result.refused;
    if (monitors.rotation_of(id) != s.rotation && !monitors.set_rotation(id, s.rotation)) ++result.refused;
    if (monitors.scale_of(id) != s.scale_percent && !monitors.set_scale(id, s.scale_percent)) ++result.refused;
  }
  // The primary, if it is there.
  for (uint32_t i = 0; i < count; ++i)
    if (match[i] >= 0 && saved.monitors[match[i]].primary) (void)layout.set_primary(layout.at(i).id);
  // The places: only for the same set of monitors, and only if they come out as a layout (touching, not overlapping).
  bool placed = all_enabled_matched && result.refused == 0;
  if (placed) {
    for (uint32_t i = 0; i < count; ++i)
      if (match[i] >= 0) (void)layout.set_position(layout.at(i).id, saved.monitors[match[i]].x, saved.monitors[match[i]].y);
    for (uint32_t i = 0; i < count && placed; ++i)
      for (uint32_t k = i + 1; k < count && placed; ++k)
        if (layout.at(i).enabled && layout.at(k).enabled && layout.at(i).rect.overlap(layout.at(k).rect) != 0) placed = false;
    placed = placed && layout.connected();
  }
  if (!placed) layout.pack_row();   // (not the same set of monitors, or the places do not fit: the default row)
  layout.normalize();
  result.status = placed ? LayoutRestore::Status::Restored : LayoutRestore::Status::Partial;
  return result;
}

}  // namespace hardware
