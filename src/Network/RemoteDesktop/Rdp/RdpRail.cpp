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

#include "Network/RemoteDesktop/Rdp/RdpRail.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

namespace rail {

const char* exec_result_text(uint16_t result) {
  switch (result) {
    case kExecOk: return "The program started.";
    case kExecHookNotLoaded: return "The remote computer could not start its RemoteApp support (its shell hook did not load).";
    case kExecDecodeFailed: return "The remote computer could not read the program's name or arguments.";
    case kExecNotInAllowList: return "The remote computer does not allow this program to be started as a RemoteApp program.";
    case kExecFileNotFound: return "The remote computer could not find the program or file.";
    case kExecFail: return "The remote computer could not start the program.";
    case kExecSessionLocked: return "The remote session is locked, so the program could not be started.";
    default: return "The remote computer could not start the program for a reason it did not explain.";
  }
}

namespace {

// A UNICODE_STRING (2.2.1.2.1): CbString and the UTF-16 bytes, at most `limit` of them and an even number.
bool read_unicode(ByteReader& r, uint64_t limit, ConstByteView* out) {
  const uint16_t size = r.le16();
  if (!r.ok() || size > limit || (size & 1)) [[unlikely]] return false;
  *out = r.take(size);
  return r.ok();
}

bool read_rects(ByteReader& r, uint16_t* count, ConstByteView* out) {
  *count = r.le16();
  *out = r.take(uint64_t{*count} * 8);
  return r.ok();
}

bool read_icon(ByteReader& r, IconInfo* icon) {
  icon->cache_entry = r.le16();
  icon->cache_id = r.u8();
  icon->bpp = r.u8();
  icon->width = r.le16();
  icon->height = r.le16();
  const bool palette = icon->bpp == 1 || icon->bpp == 4 || icon->bpp == 8;
  const uint16_t table = palette ? r.le16() : 0;
  const uint16_t mask = r.le16(), color = r.le16();
  if (!r.ok()) [[unlikely]] return false;
  const uint8_t b = icon->bpp;
  if ((!palette && b != 16 && b != 24 && b != 32) || icon->width == 0 || icon->height == 0 || icon->width > kMaxIconSide || icon->height > kMaxIconSide) [[unlikely]]
    return false;
  icon->mask = r.take(mask);
  icon->color_table = r.take(table);
  icon->color = r.take(color);
  return r.ok();
}

// The stride of a bottom-up bitmap of `height` rows held in `bytes`: at least `minimum` per row (servers pad rows to 2 or 4 bytes).
bool stride_of(uint64_t bytes, uint32_t height, uint64_t minimum, uint64_t* stride) {
  if (bytes % height != 0) [[unlikely]] return false;
  *stride = bytes / height;
  return *stride >= minimum;
}

void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

}  // namespace

// `to` becomes a copy of `from` (lists of plain values). False if memory ran out (`to` is then as it was).
template <typename T>
bool assign_list(List<T>& to, const List<T>& from) {
  if (!to.reserve(from.count())) [[unlikely]] return false;
  to.clear();
  return to.append(from.view());
}

Rect rect_at(ConstByteView rects, uint32_t index, int32_t dx, int32_t dy) {
  ByteReader r(rects.subview(uint64_t{index} * 8, 8));
  Rect out;
  out.left = int32_t{r.le16()} + dx;
  out.top = int32_t{r.le16()} + dy;
  out.right = int32_t{r.le16()} + dx;
  out.bottom = int32_t{r.le16()} + dy;
  return out;
}

ParseStatus parse_window_order(ConstByteView body, WindowOrder* out) {
  *out = WindowOrder();
  WindowOrder& o = *out;
  ByteReader r(body);
  o.fields = r.le32();
  if (!r.ok()) [[unlikely]] return ParseStatus::Corrupt;
  const uint32_t f = o.fields;
  const uint32_t types = f & (kTypeWindow | kTypeNotify | kTypeDesktop);
  if (types == kTypeWindow) {
    o.window_id = r.le32();
    if (f & kOrderIcon) {
      o.kind = WindowOrder::Kind::WindowIcon;
      o.has_icon = read_icon(r, &o.icon);
      if (!o.has_icon) [[unlikely]] return ParseStatus::Corrupt;
    } else if (f & kOrderCachedIcon) {
      o.kind = WindowOrder::Kind::WindowCachedIcon;
      o.cached.cache_entry = r.le16();
      o.cached.cache_id = r.u8();
      o.has_cached_icon = true;
    } else if (f & kStateDeleted) {
      o.kind = WindowOrder::Kind::WindowDeleted;
    } else {
      o.kind = WindowOrder::Kind::Window;
      // The fields in the order TS_WINDOW_INFO lists them.
      if (f & kFieldOwner) o.owner = r.le32();
      if (f & kFieldStyle) o.style = r.le32(), o.ex_style = r.le32();
      if (f & kFieldShow) o.show_state = r.u8();
      if ((f & kFieldTitle) && !read_unicode(r, kMaxTitleBytes, &o.title)) [[unlikely]] return ParseStatus::Corrupt;
      if (f & kFieldClientOffset) o.client_x = static_cast<int32_t>(r.le32()), o.client_y = static_cast<int32_t>(r.le32());
      if (f & kFieldClientSize) o.client_width = r.le32(), o.client_height = r.le32();
      if (f & kFieldResizeMarginX) o.margin_left = r.le32(), o.margin_right = r.le32();
      if (f & kFieldResizeMarginY) o.margin_top = r.le32(), o.margin_bottom = r.le32();
      if (f & kFieldRpContent) o.rp_content = r.u8();
      if (f & kFieldRootParent) o.root_parent = r.le32();
      if (f & kFieldWindowOffset) o.window_x = static_cast<int32_t>(r.le32()), o.window_y = static_cast<int32_t>(r.le32());
      if (f & kFieldClientDelta) o.client_delta_x = static_cast<int32_t>(r.le32()), o.client_delta_y = static_cast<int32_t>(r.le32());
      if (f & kFieldWindowSize) o.width = r.le32(), o.height = r.le32();
      if ((f & kFieldWindowRects) && !read_rects(r, &o.window_rect_count, &o.window_rects)) [[unlikely]] return ParseStatus::Corrupt;
      if (f & kFieldVisibleOffset) o.visible_x = static_cast<int32_t>(r.le32()), o.visible_y = static_cast<int32_t>(r.le32());
      if ((f & kFieldVisibility) && !read_rects(r, &o.visible_rect_count, &o.visible_rects)) [[unlikely]] return ParseStatus::Corrupt;
      if ((f & kFieldOverlayDescription) && !read_unicode(r, kMaxTitleBytes, &o.overlay_description)) [[unlikely]] return ParseStatus::Corrupt;
      if (f & kFieldTaskbarButton) o.taskbar_button = r.u8();
      if (f & kFieldEnforceServerZOrder) o.enforce_server_zorder = r.u8();
      if (f & kFieldAppBarState) o.appbar_state = r.u8();
      if (f & kFieldAppBarEdge) o.appbar_edge = r.u8();
      // (sizes past what a screen can be are not a window)
      if (o.width > 0x7FFF || o.height > 0x7FFF || o.client_width > 0x7FFF || o.client_height > 0x7FFF) [[unlikely]] return ParseStatus::Corrupt;
    }
  } else if (types == kTypeNotify) {
    o.window_id = r.le32();
    o.notify_id = r.le32();
    if (f & kStateDeleted) {
      o.kind = WindowOrder::Kind::NotifyDeleted;
    } else {
      o.kind = WindowOrder::Kind::Notify;
      if (f & kFieldNotifyVersion) o.version = r.le32();
      if ((f & kFieldNotifyTip) && !read_unicode(r, kMaxTipBytes, &o.tip)) [[unlikely]] return ParseStatus::Corrupt;
      if (f & kFieldNotifyInfoTip) {   // TS_NOTIFY_ICON_INFOTIP: Timeout, InfoFlags, InfoTipText, Title
        o.info_timeout = r.le32();
        o.info_flags = r.le32();
        if (!read_unicode(r, kMaxInfoTextBytes, &o.info_text) || !read_unicode(r, kMaxInfoTitleBytes, &o.info_title)) [[unlikely]] return ParseStatus::Corrupt;
      }
      if (f & kFieldNotifyState) o.state = r.le32();
      if (f & kOrderIcon) {
        o.has_icon = read_icon(r, &o.icon);
        if (!o.has_icon) [[unlikely]] return ParseStatus::Corrupt;
      }
      if (f & kOrderCachedIcon) {
        o.cached.cache_entry = r.le16();
        o.cached.cache_id = r.u8();
        o.has_cached_icon = true;
      }
    }
  } else if (types == kTypeDesktop) {
    if (f & kFieldDesktopNone) {
      o.kind = WindowOrder::Kind::NonMonitoredDesktop;
    } else {
      o.kind = WindowOrder::Kind::Desktop;
      if (f & kFieldDesktopActiveWindow) o.active_window = r.le32();
      if (f & kFieldDesktopZOrder) {
        o.zorder_count = r.u8();
        o.zorder = r.take(uint64_t{o.zorder_count} * 4);
      }
    }
  } else [[unlikely]] {
    return ParseStatus::Corrupt;   // (no type, or more than one)
  }
  // (Bytes after the fields known here are left: fields a later version adds come after them.)
  return r.ok() ? ParseStatus::Ok : ParseStatus::Corrupt;
}

bool decode_icon(const IconInfo& icon, List<uint32_t>* argb) {
  const uint32_t w = icon.width, h = icon.height, bpp = icon.bpp;
  if (w == 0 || h == 0 || w > kMaxIconSide || h > kMaxIconSide) [[unlikely]] return false;
  uint64_t color_stride = 0, mask_stride = 0;
  if (!stride_of(icon.color.size(), h, (uint64_t{w} * bpp + 7) / 8, &color_stride)) [[unlikely]] return false;
  const bool masked = !icon.mask.empty();
  if (masked && !stride_of(icon.mask.size(), h, (w + 7) / 8, &mask_stride)) [[unlikely]] return false;
  if (!argb->resize(uint64_t{w} * h)) [[unlikely]] return false;
  ArrayView<uint32_t> out = argb->view();
  bool any_alpha = false;
  for (uint32_t y = 0; y < h; ++y) {
    const ConstByteView row = icon.color.subview(uint64_t{h - 1 - y} * color_stride, color_stride);   // (bottom row first)
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t pixel = 0;
      switch (bpp) {
        case 1: case 4: case 8: {
          const uint32_t bit = x * bpp;
          const uint32_t index = (row[bit / 8] >> (8 - bpp - bit % 8)) & ((1u << bpp) - 1);
          uint8_t b = 0, g = 0, rr = 0;
          // (an index past the colour table is black, as GDI draws it)
          if (icon.color_table.try_get(uint64_t{index} * 4, &b) && icon.color_table.try_get(uint64_t{index} * 4 + 1, &g) &&
              icon.color_table.try_get(uint64_t{index} * 4 + 2, &rr))
            pixel = 0xFF000000u | uint32_t{rr} << 16 | uint32_t{g} << 8 | b;
          else
            pixel = 0xFF000000u;
          break;
        }
        case 16: {   // X1R5G5B5
          const uint32_t v = row[x * 2] | uint32_t{row[x * 2 + 1]} << 8;
          auto x5 = [](uint32_t c) { return (c << 3) | (c >> 2); };
          pixel = 0xFF000000u | x5((v >> 10) & 31) << 16 | x5((v >> 5) & 31) << 8 | x5(v & 31);
          break;
        }
        case 24: pixel = 0xFF000000u | uint32_t{row[x * 3 + 2]} << 16 | uint32_t{row[x * 3 + 1]} << 8 | row[x * 3]; break;
        default: {   // 32: BGRA
          const uint32_t a = row[x * 4 + 3];
          any_alpha |= a != 0;
          pixel = a << 24 | uint32_t{row[x * 4 + 2]} << 16 | uint32_t{row[x * 4 + 1]} << 8 | row[x * 4];
          break;
        }
      }
      out[uint64_t{y} * w + x] = pixel;
    }
  }
  // The AND mask: a set bit is transparent. At 32 bits per pixel it counts only when the picture has no alpha of its own.
  const bool use_mask = masked && (bpp != 32 || !any_alpha);
  if (bpp == 32 && !any_alpha) {
    for (uint32_t& p : out) p |= 0xFF000000u;
  }
  if (use_mask) {
    for (uint32_t y = 0; y < h; ++y) {
      const ConstByteView row = icon.mask.subview(uint64_t{h - 1 - y} * mask_stride, mask_stride);
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t clear = (row[x / 8] >> (7 - x % 8)) & 1;
        const uint32_t keep = 0u - (clear ^ 1u);   // (all ones where the pixel shows)
        uint32_t& p = out[uint64_t{y} * w + x];
        p = (p & 0x00FFFFFFu) | (p & 0xFF000000u & keep);
      }
    }
  }
  return true;
}

// --- builders ----------------------------------------------------------------------------------------------------------------------------------

bool build_pdu(ByteBuffer* out, uint16_t type, ConstByteView body) {
  out->clear();
  if (body.size() > kMaxPdu - kHeaderSize) [[unlikely]] return false;
  return out->put16(type) && out->put16(static_cast<uint32_t>(body.size() + kHeaderSize)) && out->append(body);
}

namespace {

template <uint32_t N>
bool build_fixed(ByteBuffer* out, uint16_t type, const uint8_t (&body)[N]) {
  return build_pdu(out, type, ConstByteView(body, N));
}

void le32_at(uint8_t* p, uint32_t v) {
  put16(p, v & 0xFFFF);
  put16(p + 2, v >> 16);
}

}  // namespace

bool build_handshake(ByteBuffer* out, uint32_t build_number) {
  uint8_t b[4];
  le32_at(b, build_number);
  return build_fixed(out, kHandshake, b);
}

bool build_client_status(ByteBuffer* out, uint32_t flags) {
  uint8_t b[4];
  le32_at(b, flags);
  return build_fixed(out, kClientStatus, b);
}

bool build_exec(ByteBuffer* out, uint16_t flags, StringView exe, StringView working_dir, StringView arguments) {
  out->clear();
  ByteBuffer e(out->allocator()), d(out->allocator()), a(out->allocator());
  if (!util::append_utf16le(&e, exe) || !util::append_utf16le(&d, working_dir) || !util::append_utf16le(&a, arguments)) [[unlikely]] return false;
  if (e.size() == 0 || e.size() > kMaxExeBytes || d.size() > kMaxWorkingDirBytes || a.size() > kMaxArgumentsBytes) [[unlikely]] return false;
  ByteBuffer body(out->allocator());
  const bool ok = body.put16(flags) && body.put16(static_cast<uint32_t>(e.size())) && body.put16(static_cast<uint32_t>(d.size())) &&
                  body.put16(static_cast<uint32_t>(a.size())) && body.append(e.view()) && body.append(d.view()) && body.append(a.view());
  return ok && build_pdu(out, kExec, body.view());
}

bool build_sysparam_u8(ByteBuffer* out, uint32_t param, uint8_t value) {
  uint8_t b[5];
  le32_at(b, param);
  b[4] = value;
  return build_fixed(out, kSysParam, b);
}

bool build_sysparam_rect(ByteBuffer* out, uint32_t param, const Rect& rect) {
  // TS_RECTANGLE_16 (left, top, right, bottom: unsigned 16-bit, the right and bottom exclusive)
  uint8_t b[12];
  le32_at(b, param);
  auto clamp16 = [](int32_t v) { return static_cast<uint32_t>(v < 0 ? 0 : v > 0xFFFF ? 0xFFFF : v); };
  put16(b + 4, clamp16(rect.left));
  put16(b + 6, clamp16(rect.top));
  put16(b + 8, clamp16(rect.right));
  put16(b + 10, clamp16(rect.bottom));
  return build_fixed(out, kSysParam, b);
}

bool build_high_contrast(ByteBuffer* out, uint32_t flags, StringView color_scheme) {
  // TS_HIGHCONTRAST (2.2.2.4.1.1): Flags, ColorSchemeLength (bytes, with the null), ColorScheme (null-terminated UTF-16).
  out->clear();
  ByteBuffer scheme(out->allocator());
  if (!util::append_utf16le(&scheme, color_scheme) || !scheme.put16(0) || scheme.size() > 512) [[unlikely]] return false;
  ByteBuffer body(out->allocator());
  const bool ok = body.put32(kSpiSetHighContrast) && body.put32(flags) && body.put32(static_cast<uint32_t>(scheme.size())) && body.append(scheme.view());
  return ok && build_pdu(out, kSysParam, body.view());
}

bool build_activate(ByteBuffer* out, uint32_t window, bool enabled) {
  uint8_t b[5];
  le32_at(b, window);
  b[4] = enabled ? 1 : 0;
  return build_fixed(out, kActivate, b);
}

bool build_syscommand(ByteBuffer* out, uint32_t window, uint16_t command) {
  uint8_t b[6];
  le32_at(b, window);
  put16(b + 4, command);
  return build_fixed(out, kSysCommand, b);
}

bool build_sysmenu(ByteBuffer* out, uint32_t window, int16_t x, int16_t y) {
  uint8_t b[8];
  le32_at(b, window);
  put16(b + 4, static_cast<uint16_t>(x));
  put16(b + 6, static_cast<uint16_t>(y));
  return build_fixed(out, kSysMenu, b);
}

bool build_notify_event(ByteBuffer* out, uint32_t window, uint32_t icon, uint32_t message) {
  uint8_t b[12];
  le32_at(b, window);
  le32_at(b + 4, icon);
  le32_at(b + 8, message);
  return build_fixed(out, kNotifyEvent, b);
}

bool build_window_move(ByteBuffer* out, uint16_t type, uint32_t window, const Rect& rect) {
  // (signed 16-bit edges: a window may hang off the screen's top or left)
  auto s16 = [](int32_t v) { return static_cast<uint16_t>(static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v)); };
  uint8_t b[12];
  le32_at(b, window);
  put16(b + 4, s16(rect.left));
  put16(b + 6, s16(rect.top));
  put16(b + 8, s16(rect.right));
  put16(b + 10, s16(rect.bottom));
  return build_fixed(out, type, b);
}

bool build_get_appid(ByteBuffer* out, uint32_t window) {
  uint8_t b[4];
  le32_at(b, window);
  return build_fixed(out, kGetAppIdReq, b);
}

bool build_u32_order(ByteBuffer* out, uint16_t type, uint32_t value) {
  uint8_t b[4];
  le32_at(b, value);
  return build_fixed(out, type, b);
}

bool build_language_ime(ByteBuffer* out, uint32_t profile_type, uint32_t language_id, uint32_t keyboard_layout) {
  // TS_RAIL_ORDER_LANGUAGEIMEINFO (2.2.2.10.2): ProfileType, LanguageID, LanguageProfileCLSID, ProfileGUID, KeyboardLayout. A keyboard layout
  // (TF_PROFILETYPE_KEYBOARDLAYOUT) has no text service: its CLSID and GUID are zero.
  uint8_t b[44] = {};
  le32_at(b, profile_type);
  le32_at(b + 4, language_id);
  le32_at(b + 40, keyboard_layout);
  return build_fixed(out, kLanguageImeInfo, b);
}

bool build_compartment(ByteBuffer* out, uint32_t ime_state, uint32_t conversion, uint32_t sentence, uint32_t kana) {
  uint8_t b[16];
  le32_at(b, ime_state);
  le32_at(b + 4, conversion);
  le32_at(b + 8, sentence);
  le32_at(b + 12, kana);
  return build_fixed(out, kCompartmentInfo, b);
}

bool build_cloak(ByteBuffer* out, uint32_t window, bool cloak) {
  uint8_t b[5];
  le32_at(b, window);
  b[4] = cloak ? 1 : 0;
  return build_fixed(out, kCloak, b);
}

}  // namespace rail

// --- the model -------------------------------------------------------------------------------------------------------------------------------

using rail::Rect;

struct RemoteApps::Notify {
  explicit Notify(allocators::IAllocator& allocator) : tip(allocator), icon(allocator) {}
  RemoteNotifyIcon info;
  String tip;
  List<uint32_t> icon;
  uint32_t icon_w = 0, icon_h = 0;
};

struct RemoteApps::Icon {
  explicit Icon(allocators::IAllocator& allocator) : pixels(allocator) {}
  List<uint32_t> pixels;
  uint32_t width = 0, height = 0;
};

RemoteApps::RemoteApps(allocators::IAllocator& allocator)
    : allocator_(allocator), windows_(allocator), notify_(allocator), icon_cache_(allocator), zorder_(allocator), changed_list_(allocator), repaints_(allocator),
      outgoing_(allocator), exe_(allocator), working_dir_(allocator), arguments_(allocator), exec_exe_(allocator), balloon_title_(allocator),
      balloon_text_(allocator) {}

RemoteApps::~RemoteApps() = default;

void RemoteApps::attach(RemoteSession* session, RemoteFramebuffer* framebuffer, void (*changed)(void*), void* context) {
  kernel::ScopedMutex lock(attach_mutex_);
  session_ = session;
  framebuffer_ = framebuffer;
  changed_ = changed;
  changed_context_ = context;
}

void RemoteApps::detach() {
  kernel::ScopedMutex lock(attach_mutex_);
  session_ = nullptr;
  framebuffer_ = nullptr;
  changed_ = nullptr;
  changed_context_ = nullptr;
}

bool RemoteApps::attached() const {
  kernel::ScopedMutex lock(attach_mutex_);
  return session_ != nullptr;
}

void RemoteApps::wake() {
  // (changed_ is set before the session's thread starts and cleared after it ended: read without the attachment's lock, which that thread never takes)
  if (changed_) changed_(changed_context_);
}

void RemoteApps::reset() {
  {
    kernel::ScopedMutex lock(mutex_);
    for (const UniquePointer<Window>& w : windows_) (void)changed_list_.push_back(w->info.id);
    windows_.clear();
    notify_.clear();
    icon_cache_.clear();
    zorder_.clear();
    repaints_.clear();
    outgoing_.clear();
    active_ = marker_ = 0;
    monitored_ = hooked_ = arc_ = false;
    handshake_ = false;
    move_window_ = move_edge_ = 0;
    __atomic_store_n(&moving_, 0u, __ATOMIC_RELEASE);
    balloon_ = false;
    display_required_ = false;
    ++serial_;
  }
  wake();
}

RemoteApps::Window* RemoteApps::find(uint32_t id) const {
  for (const UniquePointer<Window>& w : windows_)
    if (w->info.id == id) return w.get();
  return nullptr;
}

RemoteApps::Notify* RemoteApps::find_notify(uint32_t window, uint32_t id) const {
  for (const UniquePointer<Notify>& n : notify_)
    if (n->info.window == window && n->info.id == id) return n.get();
  return nullptr;
}

void RemoteApps::changed_locked(uint32_t window) {
  ++serial_;
  if (window == 0) return;   // (no window: the active one before the first, say)
  for (uint32_t w : changed_list_)
    if (w == window) return;
  (void)changed_list_.push_back(window);   // (memory short: the frame catches up at the next change)
}

void RemoteApps::repaint_locked(uint32_t window, const Rect& dirty) {
  if (dirty.empty()) return;
  ++serial_;
  for (Repaint& r : repaints_) {
    if (r.window != window) continue;
    r.dirty.left = r.dirty.left < dirty.left ? r.dirty.left : dirty.left;
    r.dirty.top = r.dirty.top < dirty.top ? r.dirty.top : dirty.top;
    r.dirty.right = r.dirty.right > dirty.right ? r.dirty.right : dirty.right;
    r.dirty.bottom = r.dirty.bottom > dirty.bottom ? r.dirty.bottom : dirty.bottom;
    return;
  }
  (void)repaints_.push_back(Repaint{window, dirty});
}

rail::ParseStatus RemoteApps::window_order(ConstByteView body) {
  rail::WindowOrder order;
  if (rail::parse_window_order(body, &order) != rail::ParseStatus::Ok) [[unlikely]] return rail::ParseStatus::Corrupt;
  bool ok;
  {
    kernel::ScopedMutex lock(mutex_);
    ok = apply(order);
  }
  wake();
  return ok ? rail::ParseStatus::Ok : rail::ParseStatus::Corrupt;
}

bool RemoteApps::icon_from(const rail::WindowOrder& o, List<uint32_t>* argb, uint32_t* width, uint32_t* height) {
  using rail::kIconCaches;
  using rail::kIconCacheEntries;
  if (icon_cache_.count() == 0 && !icon_cache_.resize(uint64_t{kIconCaches} * kIconCacheEntries)) [[unlikely]] return false;
  if (o.has_icon) {
    if (!rail::decode_icon(o.icon, argb)) [[unlikely]] return false;
    *width = o.icon.width;
    *height = o.icon.height;
    // Kept in the cache when it names a slot (0xFF / 0xFFFF: not cached).
    if (o.icon.cache_id == 0xFF || o.icon.cache_entry == 0xFFFF) return true;
    if (o.icon.cache_id >= kIconCaches || o.icon.cache_entry >= kIconCacheEntries) [[unlikely]] return false;
    UniquePointer<Icon>& slot = icon_cache_[uint64_t{o.icon.cache_id} * kIconCacheEntries + o.icon.cache_entry];
    if (!slot) slot = UniquePointer<Icon>::make(allocator_, allocator_);
    if (!slot || !rail::assign_list(slot->pixels, *argb)) [[unlikely]] return false;
    slot->width = *width;
    slot->height = *height;
    return true;
  }
  if (o.cached.cache_id >= kIconCaches || o.cached.cache_entry >= kIconCacheEntries) [[unlikely]] return false;
  const UniquePointer<Icon>& slot = icon_cache_[uint64_t{o.cached.cache_id} * kIconCacheEntries + o.cached.cache_entry];
  if (!slot) [[unlikely]] return false;   // (a cached icon the server never sent)
  if (!rail::assign_list(*argb, slot->pixels)) [[unlikely]] return false;
  *width = slot->width;
  *height = slot->height;
  return true;
}

bool RemoteApps::apply(const rail::WindowOrder& o) {
  using Kind = rail::WindowOrder::Kind;
  switch (o.kind) {
    case Kind::Window: return apply_window(o);
    case Kind::WindowIcon:
    case Kind::WindowCachedIcon: {
      Window* w = find(o.window_id);
      if (!w) [[unlikely]] return false;   // (an icon of a window the server never made)
      List<uint32_t> pixels(allocator_);
      uint32_t width = 0, height = 0;
      if (!icon_from(o, &pixels, &width, &height)) [[unlikely]] return false;
      if (o.fields & rail::kFieldIconOverlay) return true;   // (the taskbar button's overlay: the taskbar shows none, but its cache entry is kept)
      const bool big = (o.fields & rail::kFieldIconBig) != 0;
      if (!rail::assign_list(big ? w->big_icon : w->icon, pixels)) [[unlikely]] return false;
      (big ? w->big_w : w->icon_w) = width;
      (big ? w->big_h : w->icon_h) = height;
      w->info.icon_serial = ++icon_serial_;
      changed_locked(w->info.id);
      return true;
    }
    case Kind::WindowDeleted: {
      for (uint64_t i = 0; i < windows_.count(); ++i) {
        if (windows_[i]->info.id != o.window_id) continue;
        (void)windows_.remove_at(i);
        break;
      }
      for (uint64_t i = 0; i < zorder_.count(); ++i)
        if (zorder_[i] == o.window_id) (void)zorder_.remove_at(i--);
      if (active_ == o.window_id) active_ = 0;
      if (__atomic_load_n(&moving_, __ATOMIC_ACQUIRE) == o.window_id) __atomic_store_n(&moving_, 0u, __ATOMIC_RELEASE);
      if (move_window_ == o.window_id) move_window_ = 0;
      changed_locked(o.window_id);
      return true;
    }
    case Kind::Notify:
      return apply_notify(o);
    case Kind::NotifyDeleted:
      for (uint64_t i = 0; i < notify_.count(); ++i) {
        if (notify_[i]->info.window != o.window_id || notify_[i]->info.id != o.notify_id) continue;
        (void)notify_.remove_at(i);
        break;
      }
      ++serial_;
      return true;
    case Kind::Desktop: {
      monitored_ = true;
      hooked_ = (o.fields & rail::kFieldDesktopHooked) != 0;
      if (o.fields & rail::kFieldDesktopArcBegan) arc_ = true;
      if (o.fields & rail::kFieldDesktopArcCompleted) arc_ = false;
      if (o.fields & rail::kFieldDesktopActiveWindow) {
        if (active_ != o.active_window) {
          changed_locked(active_);
          changed_locked(o.active_window);
        }
        active_ = o.active_window;
      }
      if (o.fields & rail::kFieldDesktopZOrder) {
        List<uint32_t> order(allocator_);
        ByteReader r(o.zorder);
        for (uint32_t i = 0; i < o.zorder_count; ++i)
          if (!order.push_back(r.le32())) [[unlikely]] return false;
        if (!rail::assign_list(zorder_, order)) [[unlikely]] return false;
        for (const UniquePointer<Window>& w : windows_) changed_locked(w->info.id);
      }
      ++serial_;
      return true;
    }
    case Kind::NonMonitoredDesktop:
      monitored_ = hooked_ = arc_ = false;
      zorder_.clear();
      ++serial_;
      return true;
  }
  return false;
}

bool RemoteApps::apply_window(const rail::WindowOrder& o) {
  using namespace rail;
  Window* w = find(o.window_id);
  if (!w) {   // (new, or an existing one this end has not seen: the server's view of it counts)
    UniquePointer<Window> made = UniquePointer<Window>::make(allocator_, allocator_);
    if (!made) [[unlikely]] return false;
    made->info.id = o.window_id;
    w = made.get();
    if (!windows_.push_back(util::move(made))) [[unlikely]] return false;
  }
  RemoteWindowInfo& i = w->info;
  const uint32_t f = o.fields;
  const Rect before{i.x, i.y, i.x + static_cast<int32_t>(i.width), i.y + static_cast<int32_t>(i.height)};
  if (f & kFieldOwner) i.owner = o.owner;
  if (f & kFieldStyle) i.style = o.style, i.ex_style = o.ex_style;
  if (f & kFieldShow) i.show_state = o.show_state;
  if (f & kFieldTitle) {
    String title(allocator_);
    if (!util::append_utf8_from_utf16le(&title, o.title)) [[unlikely]] return false;
    w->title = util::move(title);
  }
  if (f & kFieldClientOffset) i.client_x = o.client_x, i.client_y = o.client_y;
  if (f & kFieldClientSize) i.client_width = o.client_width, i.client_height = o.client_height;
  if (f & kFieldResizeMarginX) i.margin_left = o.margin_left, i.margin_right = o.margin_right;
  if (f & kFieldResizeMarginY) i.margin_top = o.margin_top, i.margin_bottom = o.margin_bottom;
  if (f & kFieldRpContent) i.rp_content = o.rp_content;
  if (f & kFieldRootParent) i.root_parent = o.root_parent;
  if (f & kFieldWindowOffset) i.x = o.window_x, i.y = o.window_y;
  if (f & kFieldClientDelta) i.client_delta_x = o.client_delta_x, i.client_delta_y = o.client_delta_y;
  if (f & kFieldWindowSize) i.width = o.width, i.height = o.height;
  if (f & kFieldWindowRects) {
    List<Rect> rects(allocator_);
    for (uint32_t k = 0; k < o.window_rect_count; ++k)
      if (!rects.push_back(rect_at(o.window_rects, k, 0, 0))) [[unlikely]] return false;
    if (!rail::assign_list(w->window_rects, rects)) [[unlikely]] return false;
    w->has_window_rects = true;
  }
  if (f & kFieldVisibleOffset) w->visible_x = o.visible_x, w->visible_y = o.visible_y;
  if (f & kFieldVisibility) {
    List<Rect> rects(allocator_);
    for (uint32_t k = 0; k < o.visible_rect_count; ++k)
      if (!rects.push_back(rect_at(o.visible_rects, k, 0, 0))) [[unlikely]] return false;
    if (!rail::assign_list(w->visible_rects, rects)) [[unlikely]] return false;
    w->has_visibility = true;
  }
  if (f & kFieldOverlayDescription) {
    String text(allocator_);
    if (!util::append_utf8_from_utf16le(&text, o.overlay_description)) [[unlikely]] return false;
    w->overlay = util::move(text);
  }
  if (f & kFieldTaskbarButton) i.taskbar_button = o.taskbar_button;
  if (f & kFieldEnforceServerZOrder) i.enforce_server_zorder = o.enforce_server_zorder != 0;
  if (f & kFieldAppBarState) i.appbar_state = o.appbar_state;
  if (f & kFieldAppBarEdge) i.appbar_edge = o.appbar_edge;
  changed_locked(i.id);
  // The picture moved or its region changed: all of it is painted again (and what it left, for the window under it).
  const Rect after{i.x, i.y, i.x + static_cast<int32_t>(i.width), i.y + static_cast<int32_t>(i.height)};
  if ((f & (kFieldWindowOffset | kFieldWindowSize | kFieldVisibility | kFieldVisibleOffset | kFieldWindowRects)) ||
      before.left != after.left || before.top != after.top)
    repaint_locked(i.id, Rect{0, 0, static_cast<int32_t>(i.width), static_cast<int32_t>(i.height)});
  return true;
}

bool RemoteApps::apply_notify(const rail::WindowOrder& o) {
  Notify* n = find_notify(o.window_id, o.notify_id);
  if (!n) {
    UniquePointer<Notify> made = UniquePointer<Notify>::make(allocator_, allocator_);
    if (!made) [[unlikely]] return false;
    made->info.window = o.window_id;
    made->info.id = o.notify_id;
    n = made.get();
    if (!notify_.push_back(util::move(made))) [[unlikely]] return false;
  }
  if (o.fields & rail::kFieldNotifyVersion) n->info.version = o.version;
  if (o.fields & rail::kFieldNotifyTip) {
    String tip(allocator_);
    if (!util::append_utf8_from_utf16le(&tip, o.tip)) [[unlikely]] return false;
    n->tip = util::move(tip);
  }
  if (o.fields & rail::kFieldNotifyState) n->info.state = o.state;
  if (o.has_icon || o.has_cached_icon) {
    List<uint32_t> pixels(allocator_);
    uint32_t width = 0, height = 0;
    if (!icon_from(o, &pixels, &width, &height)) [[unlikely]] return false;
    if (!rail::assign_list(n->icon, pixels)) [[unlikely]] return false;
    n->icon_w = width;
    n->icon_h = height;
  }
  if ((o.fields & rail::kFieldNotifyInfoTip) && !o.info_text.empty()) {   // a balloon (an empty text takes one down)
    String title(allocator_), text(allocator_);
    if (!util::append_utf8_from_utf16le(&title, o.info_title) || !util::append_utf8_from_utf16le(&text, o.info_text)) [[unlikely]] return false;
    balloon_title_ = util::move(title);
    balloon_text_ = util::move(text);
    balloon_window_ = o.window_id;
    balloon_id_ = o.notify_id;
    balloon_timeout_ = o.info_timeout;
    balloon_flags_ = o.info_flags;
    balloon_ = true;
  }
  n->info.serial = ++serial_;
  return true;
}

void RemoteApps::handshake(uint32_t build_number, uint32_t flags, bool ex) {
  {
    kernel::ScopedMutex lock(mutex_);
    handshake_ = true;
    build_ = build_number;
    handshake_flags_ = ex ? flags : 0;
    ++serial_;
  }
  wake();
}

void RemoteApps::exec_result(const RemoteExecResult& result, ConstByteView exe_utf16) {
  {
    kernel::ScopedMutex lock(mutex_);
    exec_ = result;
    exec_exe_.clear();
    (void)util::append_utf8_from_utf16le(&exec_exe_, exe_utf16);   // (memory short: the program is not named in the message)
    exec_answered_ = true;
    ++serial_;
  }
  wake();
}

void RemoteApps::server_sysparam(uint32_t param, uint8_t value) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (param == rail::kSpiSetScreenSaveActive) screen_saver_ = value != 0;
    if (param == rail::kSpiSetScreenSaveSecure) screen_saver_secure_ = value != 0;
    ++serial_;
  }
  wake();
}

void RemoteApps::min_max_info(uint32_t window, const int16_t v[8]) {
  {
    kernel::ScopedMutex lock(mutex_);
    Window* w = find(window);
    if (!w) return;
    RemoteWindowInfo& i = w->info;
    i.has_min_max = true;
    i.max_width = v[0], i.max_height = v[1], i.max_x = v[2], i.max_y = v[3];
    i.min_track_width = v[4], i.min_track_height = v[5], i.max_track_width = v[6], i.max_track_height = v[7];
    changed_locked(window);
  }
  wake();
}

void RemoteApps::local_move_size(uint32_t window, bool start, uint16_t type, int16_t, int16_t) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (start) {
      // The edges and a mouse move are run with the mouse; a keyboard move or size is too (the pointer moves the window, a click ends it).
      move_window_ = window;
      move_edge_ = type == rail::kMoveSizeKeyMove ? rail::kMoveSizeMove : type == rail::kMoveSizeKeySize ? 8u : type;
      __atomic_store_n(&moving_, window, __ATOMIC_RELEASE);
    } else {
      if (move_window_ == window) move_window_ = 0;
      if (__atomic_load_n(&moving_, __ATOMIC_ACQUIRE) == window) __atomic_store_n(&moving_, 0u, __ATOMIC_RELEASE);
      changed_locked(window);   // (the server's last word on where it is comes as a window order)
    }
    ++serial_;
  }
  wake();
}

void RemoteApps::app_id(uint32_t window, ConstByteView id_utf16, uint32_t process_id, ConstByteView image_utf16) {
  {
    kernel::ScopedMutex lock(mutex_);
    Window* w = find(window);
    if (!w) return;
    // (fixed fields of 520 bytes holding a null-terminated string)
    auto until_null = [](ConstByteView v) {
      for (uint64_t k = 0; k + 1 < v.size(); k += 2)
        if (v[k] == 0 && v[k + 1] == 0) return v.first(k);
      return v.first(v.size() & ~uint64_t{1});
    };
    w->app_id.clear();
    w->image.clear();
    (void)util::append_utf8_from_utf16le(&w->app_id, until_null(id_utf16));
    (void)util::append_utf8_from_utf16le(&w->image, until_null(image_utf16));
    w->process_id = process_id;
    changed_locked(window);
  }
  wake();
}

void RemoteApps::language_bar(uint32_t status) {
  {
    kernel::ScopedMutex lock(mutex_);
    langbar_ = status;
    ++serial_;
  }
  wake();
}

void RemoteApps::language_ime(uint32_t profile_type, uint32_t language_id, uint32_t keyboard_layout) {
  {
    kernel::ScopedMutex lock(mutex_);
    ime_profile_ = profile_type, ime_language_ = language_id, ime_layout_ = keyboard_layout;
    ++serial_;
  }
  wake();
}

void RemoteApps::compartment(uint32_t ime_state, uint32_t conversion, uint32_t sentence, uint32_t kana) {
  {
    kernel::ScopedMutex lock(mutex_);
    ime_state_[0] = ime_state, ime_state_[1] = conversion, ime_state_[2] = sentence, ime_state_[3] = kana;
    ++serial_;
  }
  wake();
}

void RemoteApps::zorder_marker(uint32_t window) {
  {
    kernel::ScopedMutex lock(mutex_);
    marker_ = window;
    for (const UniquePointer<Window>& w : windows_) changed_locked(w->info.id);
  }
  wake();
}

void RemoteApps::cloak(uint32_t window, bool cloaked) {
  {
    kernel::ScopedMutex lock(mutex_);
    Window* w = find(window);
    if (!w) return;
    w->info.cloaked = cloaked;
    changed_locked(window);
  }
  wake();
}

void RemoteApps::power_display(bool active) {
  {
    kernel::ScopedMutex lock(mutex_);
    display_required_ = active;
    ++serial_;
  }
  wake();
}

void RemoteApps::text_scale(uint32_t scale) {
  kernel::ScopedMutex lock(mutex_);
  text_scale_ = scale;
  ++serial_;
}

void RemoteApps::caret_blink(uint32_t rate) {
  kernel::ScopedMutex lock(mutex_);
  caret_blink_ = rate;
  ++serial_;
}

bool RemoteApps::graphics_window_update(uint64_t window, ArrayView<const uint32_t> pixels, uint32_t pitch, uint32_t width, uint32_t height,
                                        uint32_t target_width, uint32_t target_height, const Rect& dirty) {
  if (width == 0 || height == 0 || width > pitch || pixels.size() / pitch < height) [[unlikely]] return false;
  {
    kernel::ScopedMutex lock(mutex_);
    Window* w = window <= 0xFFFFFFFFu ? find(static_cast<uint32_t>(window)) : nullptr;
    if (!w) return true;   // (a surface of a window that is gone, or not made yet: its next update shows it)
    const bool whole = w->pixels_w != width || w->pixels_h != height;
    if (whole && !w->pixels.resize(uint64_t{width} * height)) [[unlikely]] {
      w->pixels_w = w->pixels_h = 0;
      return false;
    }
    // The rows and columns that changed (all of them for a new size), clipped to the mapped part.
    Rect part = whole ? Rect{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)} : dirty;
    part.left = part.left < 0 ? 0 : part.left;
    part.top = part.top < 0 ? 0 : part.top;
    part.right = part.right > static_cast<int32_t>(width) ? static_cast<int32_t>(width) : part.right;
    part.bottom = part.bottom > static_cast<int32_t>(height) ? static_cast<int32_t>(height) : part.bottom;
    if (part.empty()) return true;
    const uint64_t n = static_cast<uint64_t>(part.right - part.left);
    for (int32_t y = part.top; y < part.bottom; ++y) {
      const uint64_t row = static_cast<uint64_t>(y), left = static_cast<uint64_t>(part.left);
      ArrayView<uint32_t> to = w->pixels.view().subview(row * width + left, n);
      to.copy_from(pixels.subview(row * pitch + left, n));
      for (uint32_t& p : to) p |= 0xFF000000u;   // (the surfaces are opaque on the screen, as the output is)
    }
    w->pixels_w = width, w->pixels_h = height;
    w->target_w = target_width ? target_width : width;
    w->target_h = target_height ? target_height : height;
    if (!w->info.graphics) changed_locked(w->info.id);
    w->info.graphics = true;
    // The part that changed, in the window's (shown) pixels.
    Rect shown = part;
    if (w->target_w != width || w->target_h != height) {
      shown.left = static_cast<int32_t>(int64_t{shown.left} * w->target_w / width);
      shown.right = static_cast<int32_t>((int64_t{shown.right} * w->target_w + width - 1) / width);
      shown.top = static_cast<int32_t>(int64_t{shown.top} * w->target_h / height);
      shown.bottom = static_cast<int32_t>((int64_t{shown.bottom} * w->target_h + height - 1) / height);
    }
    repaint_locked(w->info.id, shown);
  }
  wake();
  return true;
}

void RemoteApps::graphics_window_unmapped(uint64_t window) {
  {
    kernel::ScopedMutex lock(mutex_);
    Window* w = window <= 0xFFFFFFFFu ? find(static_cast<uint32_t>(window)) : nullptr;
    if (!w) return;
    w->info.graphics = false;
    w->pixels.clear();
    w->pixels_w = w->pixels_h = w->target_w = w->target_h = 0;
    changed_locked(w->info.id);
    repaint_locked(w->info.id, Rect{0, 0, static_cast<int32_t>(w->info.width), static_cast<int32_t>(w->info.height)});
  }
  wake();
}

bool RemoteApps::queue_locked(const ByteBuffer& pdu, bool front) {
  UniquePointer<ByteBuffer> copy = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!copy || !copy->append(pdu.view())) [[unlikely]] return false;
  return front ? outgoing_.insert(0, util::move(copy)) : outgoing_.push_back(util::move(copy));
}

bool RemoteApps::take_outgoing(ByteBuffer* out) {
  kernel::ScopedMutex lock(mutex_);
  if (outgoing_.count() == 0) return false;
  out->clear();
  const bool ok = out->append(outgoing_[0]->view());
  (void)outgoing_.remove_at(0);
  return ok;
}

bool RemoteApps::set_program(StringView exe, StringView working_dir, StringView arguments, bool file) {
  kernel::ScopedMutex lock(mutex_);
  file_ = file;
  return exe_.assign(exe) && working_dir_.assign(working_dir) && arguments_.assign(arguments);
}

bool RemoteApps::queue_start() {
  using namespace rail;
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  List<UniquePointer<ByteBuffer>> start(allocator_);
  auto add = [&](bool built) {
    if (!built) [[unlikely]] return false;
    UniquePointer<ByteBuffer> copy = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    return copy && copy->append(pdu.view()) && start.push_back(util::move(copy));
  };
  const Parameters& p = parameters_;
  // Handshake, Client Information, the system parameters (those 3.2.5.1.4 asks for at the start), the input language, then Client Execute.
  const uint16_t exec_flags = static_cast<uint16_t>(kExecExpandWorkingDir | kExecExpandArguments | kExecTranslateFiles | (file_ ? kExecFile : 0));
  const bool ok = add(build_handshake(&pdu, RailChannel::kBuildNumber)) && add(build_client_status(&pdu, kClientStatusOffered)) &&
                  add(build_high_contrast(&pdu, kHighContrastAvailable | (p.high_contrast ? kHighContrastOn : 0), StringView())) &&
                  add(build_sysparam_u8(&pdu, kSpiSetMouseButtonSwap, p.mouse_swap)) && add(build_sysparam_u8(&pdu, kSpiSetKeyboardPref, p.keyboard_pref)) &&
                  add(build_sysparam_u8(&pdu, kSpiSetDragFullWindows, p.drag_full_windows)) &&
                  add(build_sysparam_u8(&pdu, kSpiSetKeyboardCues, p.keyboard_cues)) && add(build_sysparam_rect(&pdu, kSpiSetWorkArea, p.work)) &&
                  add(build_sysparam_rect(&pdu, kSpiTaskbarPos, p.taskbar)) && add(build_sysparam_rect(&pdu, kSpiDisplayChange, p.display)) &&
                  add(build_language_ime(&pdu, 2 /* TF_PROFILETYPE_KEYBOARDLAYOUT */, p.keyboard_layout & 0xFFFF, p.keyboard_layout)) &&
                  // (not again on a new connection to the same session - an automatic reconnection: the program runs there already)
                  (exec_answered_ || add(build_exec(&pdu, exec_flags, exe_.view(), working_dir_.view(), arguments_.view())));
  if (!ok) [[unlikely]] return false;
  for (uint64_t i = 0; i < start.count(); ++i)
    if (!outgoing_.insert(i, util::move(start[i]))) [[unlikely]] return false;
  return true;
}

uint64_t RemoteApps::serial() const {
  kernel::ScopedMutex lock(mutex_);
  return serial_;
}

bool RemoteApps::handshake_done() const {
  kernel::ScopedMutex lock(mutex_);
  return handshake_;
}

uint32_t RemoteApps::server_build() const {
  kernel::ScopedMutex lock(mutex_);
  return build_;
}

uint32_t RemoteApps::handshake_flags() const {
  kernel::ScopedMutex lock(mutex_);
  return handshake_flags_;
}

bool RemoteApps::exec_answered(RemoteExecResult* result, String* exe) const {
  kernel::ScopedMutex lock(mutex_);
  if (!exec_answered_) return false;
  *result = exec_;
  if (exe) (void)exe->assign(exec_exe_.view());
  return true;
}

void RemoteApps::windows(List<uint32_t>* out) const {
  kernel::ScopedMutex lock(mutex_);
  out->clear();
  auto shown = [](const Window& w) { return !w.info.cloaked && w.info.show_state != rail::kShowHide; };
  // The marker of a Z-Order Sync goes to the bottom; then the server's z-order (top first, so taken from its end); then the windows it does not
  // list yet (new ones, on top).
  if (const Window* m = find(marker_); m && shown(*m)) (void)out->push_back(marker_);
  for (uint64_t k = zorder_.count(); k-- > 0;) {
    const Window* w = find(zorder_[k]);
    if (w && shown(*w) && zorder_[k] != marker_) (void)out->push_back(zorder_[k]);
  }
  for (const UniquePointer<Window>& w : windows_) {
    if (!shown(*w) || w->info.id == marker_) continue;
    bool listed = false;
    for (uint32_t z : zorder_) listed |= z == w->info.id;
    if (!listed) (void)out->push_back(w->info.id);
  }
}

bool RemoteApps::window(uint32_t id, RemoteWindowInfo* out, String* title) const {
  kernel::ScopedMutex lock(mutex_);
  const Window* w = find(id);
  if (!w) return false;
  *out = w->info;
  out->active = active_ == id;
  if (title) (void)title->assign(w->title.view());
  return true;
}

uint32_t RemoteApps::active_window() const {
  kernel::ScopedMutex lock(mutex_);
  return active_;
}

bool RemoteApps::visible_parts(uint32_t id, List<Rect>* out) const {
  kernel::ScopedMutex lock(mutex_);
  out->clear();
  const Window* w = find(id);
  if (!w) return false;
  const RemoteWindowInfo& i = w->info;
  if (!w->has_visibility) return out->push_back(Rect{i.x, i.y, i.x + static_cast<int32_t>(i.width), i.y + static_cast<int32_t>(i.height)});
  for (const Rect& r : w->visible_rects)
    if (!out->push_back(Rect{r.left + w->visible_x, r.top + w->visible_y, r.right + w->visible_x, r.bottom + w->visible_y})) [[unlikely]] return false;
  return true;
}

bool RemoteApps::icon(uint32_t id, bool big, List<uint32_t>* argb, uint32_t* width, uint32_t* height) const {
  kernel::ScopedMutex lock(mutex_);
  const Window* w = find(id);
  if (!w) return false;
  // The size asked for, else the other one.
  const bool use_big = big ? w->big_w != 0 : w->icon_w == 0;
  const List<uint32_t>& p = use_big ? w->big_icon : w->icon;
  if (p.count() == 0 || !argb->resize(p.count())) return false;
  argb->view().copy_from(p.view());
  *width = use_big ? w->big_w : w->icon_w;
  *height = use_big ? w->big_h : w->icon_h;
  return true;
}

bool RemoteApps::app_id(uint32_t id, String* out, uint32_t* process_id, String* image) const {
  kernel::ScopedMutex lock(mutex_);
  const Window* w = find(id);
  if (!w || w->app_id.empty()) return false;
  if (process_id) *process_id = w->process_id;
  if (image) (void)image->assign(w->image.view());
  return out->assign(w->app_id.view());
}

bool RemoteApps::overlay_description(uint32_t id, String* out) const {
  kernel::ScopedMutex lock(mutex_);
  const Window* w = find(id);
  return w && out->assign(w->overlay.view());
}

void RemoteApps::take_changes(List<uint32_t>* changed, List<Repaint>* repainted) {
  kernel::ScopedMutex lock(mutex_);
  changed->clear();
  repainted->clear();
  (void)changed->append(changed_list_.view());
  (void)repainted->append(repaints_.view());
  changed_list_.clear();
  repaints_.clear();
}

void RemoteApps::framebuffer_damage(const Rect& damage) {
  kernel::ScopedMutex lock(mutex_);
  for (const UniquePointer<Window>& w : windows_) {
    const RemoteWindowInfo& i = w->info;
    if (i.graphics) continue;
    const int32_t right = i.x + static_cast<int32_t>(i.width), bottom = i.y + static_cast<int32_t>(i.height);
    const Rect cut{damage.left > i.x ? damage.left : i.x, damage.top > i.y ? damage.top : i.y, damage.right < right ? damage.right : right,
                   damage.bottom < bottom ? damage.bottom : bottom};
    if (cut.empty()) continue;
    repaint_locked(i.id, Rect{cut.left - i.x, cut.top - i.y, cut.right - i.x, cut.bottom - i.y});
  }
}

uint32_t RemoteApps::take_move_size(uint32_t* edge) {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t window = move_window_;
  *edge = move_edge_;
  move_window_ = move_edge_ = 0;
  return window;
}

void RemoteApps::notify_icons(List<RemoteNotifyIcon>* out) const {
  kernel::ScopedMutex lock(mutex_);
  out->clear();
  for (const UniquePointer<Notify>& n : notify_) (void)out->push_back(n->info);
}

bool RemoteApps::notify_icon(uint32_t window, uint32_t id, String* tip, List<uint32_t>* argb, uint32_t* width, uint32_t* height) const {
  kernel::ScopedMutex lock(mutex_);
  const Notify* n = find_notify(window, id);
  if (!n) return false;
  if (tip) (void)tip->assign(n->tip.view());
  if (argb) {
    if (!argb->resize(n->icon.count())) [[unlikely]] return false;
    argb->view().copy_from(n->icon.view());
    *width = n->icon_w;
    *height = n->icon_h;
  }
  return true;
}

bool RemoteApps::take_balloon(uint32_t* window, uint32_t* id, String* title, String* text, uint32_t* timeout, uint32_t* flags) {
  kernel::ScopedMutex lock(mutex_);
  if (!balloon_) return false;
  balloon_ = false;
  *window = balloon_window_, *id = balloon_id_, *timeout = balloon_timeout_, *flags = balloon_flags_;
  return title->assign(balloon_title_.view()) && text->assign(balloon_text_.view());
}

uint32_t RemoteApps::language_bar_status() const {
  kernel::ScopedMutex lock(mutex_);
  return langbar_;
}

bool RemoteApps::screen_saver(bool* secure) const {
  kernel::ScopedMutex lock(mutex_);
  if (secure) *secure = screen_saver_secure_;
  return screen_saver_;
}

bool RemoteApps::display_required() const {
  kernel::ScopedMutex lock(mutex_);
  return display_required_;
}

uint32_t RemoteApps::server_text_scale() const {
  kernel::ScopedMutex lock(mutex_);
  return text_scale_;
}

uint32_t RemoteApps::server_caret_blink() const {
  kernel::ScopedMutex lock(mutex_);
  return caret_blink_;
}

void RemoteApps::server_language(uint32_t* profile_type, uint32_t* language_id, uint32_t* keyboard_layout) const {
  kernel::ScopedMutex lock(mutex_);
  *profile_type = ime_profile_, *language_id = ime_language_, *keyboard_layout = ime_layout_;
}

void RemoteApps::server_compartment(uint32_t out[4]) const {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < 4; ++i) out[i] = ime_state_[i];
}

uint32_t RemoteApps::zorder_marker() const {
  kernel::ScopedMutex lock(mutex_);
  return marker_;
}

bool RemoteApps::monitored(bool* hooked, bool* arc) const {
  kernel::ScopedMutex lock(mutex_);
  if (hooked) *hooked = hooked_;
  if (arc) *arc = arc_;
  return monitored_;
}

uint32_t RemoteApps::window_count() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(windows_.count());
}

uint64_t RemoteApps::outgoing_count() const {
  kernel::ScopedMutex lock(mutex_);
  return outgoing_.count();
}

// --- input ---------------------------------------------------------------------------------------------------------------------------------

void RemoteApps::key(uint8_t usage, bool pressed, uint8_t modifiers) {
  kernel::ScopedMutex lock(attach_mutex_);
  if (session_) session_->key(usage, pressed, modifiers);
}

void RemoteApps::pointer(int32_t x, int32_t y, uint8_t buttons) {
  kernel::ScopedMutex lock(attach_mutex_);
  if (session_) session_->pointer(x, y, buttons);
}

void RemoteApps::wheel(int32_t x, int32_t y, uint8_t buttons, int32_t vertical, int32_t horizontal) {
  kernel::ScopedMutex lock(attach_mutex_);
  if (session_) session_->wheel(x, y, buttons, vertical, horizontal);
}

bool RemoteApps::request_size(uint32_t width, uint32_t height) {
  kernel::ScopedMutex lock(attach_mutex_);
  return session_ && session_->request_size(width, height);
}

// --- requests to the server --------------------------------------------------------------------------------------------------------------------

bool RemoteApps::activate(uint32_t window, bool active) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && find(window) && rail::build_activate(&pdu, window, active) && queue_locked(pdu);
}

bool RemoteApps::system_command(uint32_t window, uint16_t command) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && find(window) && rail::build_syscommand(&pdu, window, command) && queue_locked(pdu);
}

bool RemoteApps::system_menu(uint32_t window, int32_t x, int32_t y) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  auto s16 = [](int32_t v) { return static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v); };
  return handshake_ && find(window) && rail::build_sysmenu(&pdu, window, s16(x), s16(y)) && queue_locked(pdu);
}

bool RemoteApps::notify_event(uint32_t window, uint32_t icon, uint32_t message) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && find_notify(window, icon) && rail::build_notify_event(&pdu, window, icon, message) && queue_locked(pdu);
}

bool RemoteApps::move_window(uint32_t window, const Rect& asked) {
  kernel::ScopedMutex lock(mutex_);
  const Window* w = find(window);
  if (!handshake_ || !w) return false;
  // Within the server's limits for the window's size (Min Max Info), keeping the edge that did not move where it is.
  Rect r = asked;
  if (w->info.has_min_max) {
    const RemoteWindowInfo& i = w->info;
    const int32_t width = r.right - r.left, height = r.bottom - r.top;
    const int32_t min_w = i.min_track_width > 0 ? i.min_track_width : 0, min_h = i.min_track_height > 0 ? i.min_track_height : 0;
    const int32_t max_w = i.max_track_width > 0 ? i.max_track_width : 0x7FFF, max_h = i.max_track_height > 0 ? i.max_track_height : 0x7FFF;
    const int32_t fit_w = width < min_w ? min_w : width > max_w ? max_w : width, fit_h = height < min_h ? min_h : height > max_h ? max_h : height;
    if (fit_w != width) r.left == w->info.x ? (r.right = r.left + fit_w) : (r.left = r.right - fit_w);
    if (fit_h != height) r.top == w->info.y ? (r.bottom = r.top + fit_h) : (r.top = r.bottom - fit_h);
  }
  ByteBuffer pdu(allocator_);
  if (!rail::build_window_move(&pdu, rail::kWindowMove, window, r) || !queue_locked(pdu)) [[unlikely]] return false;
  if (__atomic_load_n(&moving_, __ATOMIC_ACQUIRE) == window) __atomic_store_n(&moving_, 0u, __ATOMIC_RELEASE);
  return true;
}

bool RemoteApps::snap_window(uint32_t window, const Rect& rect) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && (handshake_flags_ & rail::kHandshakeExSnapArrange) && find(window) && rail::build_window_move(&pdu, rail::kSnapArrange, window, rect) &&
         queue_locked(pdu);
}

bool RemoteApps::request_app_id(uint32_t window) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && find(window) && rail::build_get_appid(&pdu, window) && queue_locked(pdu);
}

bool RemoteApps::set_cloak(uint32_t window, bool cloak) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && find(window) && rail::build_cloak(&pdu, window, cloak) && queue_locked(pdu);
}

bool RemoteApps::send_language_bar(uint32_t status) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && rail::build_u32_order(&pdu, rail::kLangBarInfo, status) && queue_locked(pdu);
}

bool RemoteApps::send_compartment(uint32_t ime_state, uint32_t conversion, uint32_t sentence, uint32_t kana) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && rail::build_compartment(&pdu, ime_state, conversion, sentence, kana) && queue_locked(pdu);
}

bool RemoteApps::send_text_scale(uint32_t scale) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && (handshake_flags_ & rail::kHandshakeExTextScale) && rail::build_u32_order(&pdu, rail::kTextScaleInfo, scale) && queue_locked(pdu);
}

bool RemoteApps::send_caret_blink(uint32_t rate) {
  kernel::ScopedMutex lock(mutex_);
  ByteBuffer pdu(allocator_);
  return handshake_ && (handshake_flags_ & rail::kHandshakeExCaretBlink) && rail::build_u32_order(&pdu, rail::kCaretBlinkInfo, rate) && queue_locked(pdu);
}

bool RemoteApps::display_changed(const Rect& display, const Rect& work, const Rect& taskbar) {
  kernel::ScopedMutex lock(mutex_);
  parameters_.display = display, parameters_.work = work, parameters_.taskbar = taskbar;
  if (!handshake_) return true;   // (sent with the handshake)
  ByteBuffer pdu(allocator_);
  return rail::build_sysparam_rect(&pdu, rail::kSpiSetWorkArea, work) && queue_locked(pdu) && rail::build_sysparam_rect(&pdu, rail::kSpiDisplayChange, display) &&
         queue_locked(pdu) && rail::build_sysparam_rect(&pdu, rail::kSpiTaskbarPos, taskbar) && queue_locked(pdu);
}

void RemoteApps::set_parameters(const Parameters& p) {
  kernel::ScopedMutex lock(mutex_);
  parameters_ = p;
}

RemoteApps::Parameters RemoteApps::parameters() const {
  kernel::ScopedMutex lock(mutex_);
  return parameters_;
}

// --- the channel -------------------------------------------------------------------------------------------------------------------------------

bool RailChannel::fail(const char* why) { return host_.channel_fail(SessionError::Protocol, why); }

bool RailChannel::channel_message(ConstByteView message) {
  // One or more TS_RAIL_PDU_HEADER-framed PDUs.
  ByteReader r(message);
  while (!r.at_end()) {
    const uint16_t type = r.le16(), length = r.le16();
    if (!r.ok() || length < rail::kHeaderSize || length - rail::kHeaderSize > r.remaining()) [[unlikely]] return fail("a RemoteApp PDU of the wrong length");
    ByteReader body(r.take(length - rail::kHeaderSize));
    if (!handle(type, body)) return false;
  }
  return poll();
}

bool RailChannel::handle(uint16_t type, ByteReader& r) {
  using namespace rail;
  bool ok = true;
  switch (type) {
    case kHandshake:
    case kHandshakeEx: {
      const uint32_t build = r.le32();
      const uint32_t flags = type == kHandshakeEx ? r.le32() : 0;
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Handshake that is not valid");
      apps_.handshake(build, flags, type == kHandshakeEx);
      // (a second handshake - a reconnection of the shell - is answered again, the program not started twice: the server keeps it)
      if (!started_ && !apps_.queue_start()) [[unlikely]] return host_.channel_fail(SessionError::Unsupported, "the RemoteApp program's name, folder or arguments are too long");
      started_ = true;
      return true;
    }
    case kExecResult: {
      RemoteExecResult e;
      e.flags = r.le16();
      e.result = r.le16();
      e.raw = r.le32();
      (void)r.le16();   // padding
      const uint16_t length = r.le16();
      const ConstByteView exe = r.take(length);
      if (!r.ok() || length > kMaxExeBytes) [[unlikely]] return fail("a RemoteApp Execute Result that is not valid");
      apps_.exec_result(e, exe);
      return true;
    }
    case kSysParam: {
      const uint32_t param = r.le32();
      const uint8_t value = r.u8();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp System Parameters PDU that is not valid");
      apps_.server_sysparam(param, value);   // (the screen saver's; others the server may add are kept to themselves)
      return true;
    }
    case kMinMaxInfo: {
      const uint32_t window = r.le32();
      int16_t v[8];
      for (int16_t& x : v) x = static_cast<int16_t>(r.le16());
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Min Max Info that is not valid");
      apps_.min_max_info(window, v);
      return true;
    }
    case kLocalMoveSize: {
      const uint32_t window = r.le32();
      const uint16_t start = r.le16(), kind = r.le16();
      const int16_t x = static_cast<int16_t>(r.le16()), y = static_cast<int16_t>(r.le16());
      if (!r.ok() || kind == 0 || kind > kMoveSizeKeySize) [[unlikely]] return fail("a RemoteApp Local Move/Size that is not valid");
      apps_.local_move_size(window, start != 0, kind, x, y);
      return true;
    }
    case kGetAppIdResp:
    case kGetAppIdRespEx: {
      const uint32_t window = r.le32();
      const ConstByteView id = r.take(520);
      const uint32_t process = type == kGetAppIdRespEx ? r.le32() : 0;
      const ConstByteView image = type == kGetAppIdRespEx ? r.take(520) : ConstByteView();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Get AppId Response that is not valid");
      apps_.app_id(window, id, process, image);
      return true;
    }
    case kLangBarInfo: {
      const uint32_t status = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Language Bar PDU that is not valid");
      apps_.language_bar(status);
      return true;
    }
    case kLanguageImeInfo: {
      const uint32_t profile = r.le32(), language = r.le32();
      (void)r.take(32);   // the text service's CLSID and profile GUID
      const uint32_t layout = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Language/IME PDU that is not valid");
      apps_.language_ime(profile, language, layout);
      return true;
    }
    case kCompartmentInfo: {
      const uint32_t a = r.le32(), b = r.le32(), c = r.le32(), d = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Compartment Status PDU that is not valid");
      apps_.compartment(a, b, c, d);
      return true;
    }
    case kZOrderSync: {
      const uint32_t marker = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Z-Order Sync that is not valid");
      apps_.zorder_marker(marker);
      return true;
    }
    case kCloak: {
      const uint32_t window = r.le32();
      const uint8_t cloak = r.u8();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Cloak PDU that is not valid");
      apps_.cloak(window, cloak != 0);
      return true;
    }
    case kPowerDisplayRequest: {
      const uint32_t active = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Power Display Request that is not valid");
      apps_.power_display(active != 0);
      return true;
    }
    case kTextScaleInfo:
    case kCaretBlinkInfo: {
      const uint32_t value = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Text Scale or Caret Blink PDU that is not valid");
      if (type == kTextScaleInfo) apps_.text_scale(value);
      else apps_.caret_blink(value);
      return true;
    }
    case kTaskbarInfo: {   // tab registration for a client shell's taskbar: the desktop's has no tabs within a button
      (void)r.le32(), (void)r.le32(), (void)r.le32();
      if (!r.ok()) [[unlikely]] return fail("a RemoteApp Taskbar Information PDU that is not valid");
      return true;
    }
    default:
      ok = false;
  }
  return ok || fail("a RemoteApp PDU of a kind the server does not send");
}

bool RailChannel::poll() {
  if (!id_ || !started_) return true;
  ByteBuffer pdu(host_.channel_allocator());
  while (apps_.take_outgoing(&pdu))
    if (!host_.send_channel(id_, pdu.view())) return false;
  return true;
}

}  // namespace network::remote::rdp
