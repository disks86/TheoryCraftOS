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

// RemoteApp (MS-RDPERP), the parts that need no connection:
//   * the client's PDUs byte for byte (Handshake, Client Information, Client Execute, System Parameters, Activate, System Command, System Menu,
//     Notify Event, Window Move, Snap Arrange, Get AppId, Language Bar, Language/IME, Compartment, Cloak), with the limits of Client Execute;
//   * the windowing orders (2.2.1.3): a new window with every field, an existing window, deletion, the window icon at every depth (1, 4, 8, 16, 24,
//     32 bits, with and without alpha, the AND mask) and the cached icon, notification icons with tooltip, balloon and icon, the monitored and
//     non-monitored desktop;
//   * the model the desktop reads: the z-order, the visible parts, the changes and repaints, the icon caches, Min Max Info and the moves it limits,
//     Local Move/Size, the graphics pipeline's window surfaces, the queue of PDUs;
//   * the channel: the server's PDUs (Handshake and HandshakeEx, Execute Result, System Parameters, Min Max Info, Local Move/Size, Get AppId
//     Response and its extended form, Language Bar, Language/IME, Compartment, Z-Order Sync, Cloak, Power Display, Text Scale, Caret Blink, Taskbar
//     Info) and what it answers;
//   * every parser with its input cut short at each byte and with each bit flipped: no read out of bounds (ASan), no leak, no hang.

#include "Network/RemoteDesktop/Rdp/RdpRail.hpp"
#include "Utility/Utf16.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>
#include <vector>

using namespace network::remote;
using namespace network::remote::rdp;
using Bytes = std::vector<uint8_t>;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    return aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

void le16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
void le32(Bytes& v, uint32_t x) { le16(v, x & 0xFFFF), le16(v, x >> 16); }
void add(Bytes& v, const Bytes& more) { v.insert(v.end(), more.begin(), more.end()); }
uint32_t get16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t get32(const uint8_t* p) { return get16(p) | (get16(p + 2) << 16); }
Bytes utf16(const std::string& s) {
  Bytes v;
  for (char c : s) le16(v, uint8_t(c));
  return v;
}
// A UNICODE_STRING: CbString then the bytes.
void ustr(Bytes& v, const std::string& s) {
  const Bytes u = utf16(s);
  le16(v, uint32_t(u.size()));
  add(v, u);
}
ConstByteView view(const Bytes& v) { return ConstByteView(v.data(), v.size()); }
Bytes bytes(const ByteBuffer& b) { return Bytes(b.view().data(), b.view().data() + b.size()); }
std::string str(const String& s) { return std::string(s.view().data(), s.view().size()); }

// --- the windowing orders, as a server writes them (the body after OrderSize) ------------------------------------------------------------

Bytes new_window_order(uint32_t id, int32_t x, int32_t y, uint32_t w, uint32_t h, const std::string& title, uint32_t owner = 0, uint32_t style = 0x16CF0000,
                       uint32_t ex_style = 0x00040100) {
  using namespace rail;
  const uint32_t fields = kTypeWindow | kStateNew | kFieldOwner | kFieldStyle | kFieldShow | kFieldTitle | kFieldClientOffset | kFieldClientSize | kFieldResizeMarginX |
                          kFieldResizeMarginY | kFieldRpContent | kFieldRootParent | kFieldWindowOffset | kFieldClientDelta | kFieldWindowSize | kFieldWindowRects |
                          kFieldVisibleOffset | kFieldVisibility | kFieldOverlayDescription | kFieldTaskbarButton | kFieldEnforceServerZOrder |
                          kFieldAppBarState | kFieldAppBarEdge;
  Bytes v;
  le32(v, fields);
  le32(v, id);
  le32(v, owner);
  le32(v, style), le32(v, ex_style);
  v.push_back(kShowNormal);
  ustr(v, title);
  le32(v, uint32_t(x + 8)), le32(v, uint32_t(y + 31));
  le32(v, w - 16), le32(v, h - 39);
  le32(v, 4), le32(v, 5);
  le32(v, 6), le32(v, 7);
  v.push_back(1);   // RPContent
  le32(v, 0x99);    // root parent
  le32(v, uint32_t(x)), le32(v, uint32_t(y));
  le32(v, 8), le32(v, 31);
  le32(v, w), le32(v, h);
  le16(v, 1), le16(v, 0), le16(v, 0), le16(v, w), le16(v, h);   // one window rect
  le32(v, uint32_t(x)), le32(v, uint32_t(y));                    // visible offset
  le16(v, 2);                                                    // two visible rects: the top half and a piece of the bottom
  le16(v, 0), le16(v, 0), le16(v, w), le16(v, h / 2);
  le16(v, 0), le16(v, h / 2), le16(v, w / 2), le16(v, h);
  ustr(v, "3 new");
  v.push_back(0);   // taskbar button: shown
  v.push_back(0);   // enforce server z-order
  v.push_back(0);   // appbar state
  v.push_back(0);   // appbar edge
  return v;
}

Bytes move_window_order(uint32_t id, int32_t x, int32_t y, uint32_t w, uint32_t h) {
  using namespace rail;
  Bytes v;
  le32(v, kTypeWindow | kFieldWindowOffset | kFieldWindowSize);
  le32(v, id);
  le32(v, uint32_t(x)), le32(v, uint32_t(y));
  le32(v, w), le32(v, h);
  return v;
}

Bytes deleted_window_order(uint32_t id) {
  Bytes v;
  le32(v, rail::kTypeWindow | rail::kStateDeleted);
  le32(v, id);
  return v;
}

// TS_ICON_INFO: a w x h icon at `bpp` with colour bits `color`, mask `mask` and table `table` (8 bits and less).
Bytes icon_info(uint16_t entry, uint8_t cache, uint8_t bpp, uint16_t w, uint16_t h, const Bytes& mask, const Bytes& table, const Bytes& color) {
  Bytes v;
  le16(v, entry);
  v.push_back(cache);
  v.push_back(bpp);
  le16(v, w), le16(v, h);
  if (bpp <= 8) le16(v, uint32_t(table.size()));
  le16(v, uint32_t(mask.size()));
  le16(v, uint32_t(color.size()));
  add(v, mask), add(v, table), add(v, color);
  return v;
}

// A 2 x 2 32-bit icon (bottom-up rows) whose top-left pixel is opaque red with alpha.
Bytes argb_icon(uint16_t entry, uint8_t cache) {
  Bytes color = {0, 0, 0xFF, 0x80, 0, 0xFF, 0, 0xFF,    // bottom row: blue at half alpha? no: B,G,R,A = (0,0,255,128) red; (0,255,0,255) green
                 0, 0, 0xFF, 0xFF, 0xFF, 0, 0, 0xFF};  // top row: red, blue
  Bytes mask = {0, 0, 0, 0, 0, 0, 0, 0};               // (4-byte rows)
  return icon_info(entry, cache, 32, 2, 2, mask, {}, color);
}

Bytes window_icon_order(uint32_t id, const Bytes& icon, bool big) {
  Bytes v;
  le32(v, rail::kTypeWindow | rail::kOrderIcon | (big ? rail::kFieldIconBig : 0));
  le32(v, id);
  add(v, icon);
  return v;
}

Bytes cached_icon_order(uint32_t id, uint16_t entry, uint8_t cache, bool big) {
  Bytes v;
  le32(v, rail::kTypeWindow | rail::kOrderCachedIcon | (big ? rail::kFieldIconBig : 0));
  le32(v, id);
  le16(v, entry);
  v.push_back(cache);
  return v;
}

Bytes notify_order(uint32_t window, uint32_t id, const std::string& tip, const std::string& balloon_title, const std::string& balloon_text, bool icon) {
  using namespace rail;
  Bytes v;
  le32(v, kTypeNotify | kStateNew | kFieldNotifyVersion | kFieldNotifyTip | (balloon_text.empty() ? 0 : kFieldNotifyInfoTip) | kFieldNotifyState |
              (icon ? kOrderIcon : 0));
  le32(v, window);
  le32(v, id);
  le32(v, 4);   // version
  ustr(v, tip);
  if (!balloon_text.empty()) {
    le32(v, 10000);
    le32(v, kBalloonWarning);
    ustr(v, balloon_text);
    ustr(v, balloon_title);
  }
  le32(v, 0);   // state
  if (icon) add(v, argb_icon(0xFFFF, 0xFF));
  return v;
}

Bytes desktop_order(uint32_t active, const std::vector<uint32_t>& zorder) {
  using namespace rail;
  Bytes v;
  le32(v, kTypeDesktop | kFieldDesktopHooked | kFieldDesktopActiveWindow | kFieldDesktopZOrder);
  le32(v, active);
  v.push_back(uint8_t(zorder.size()));
  for (uint32_t w : zorder) le32(v, w);
  return v;
}

// Every prefix of `order` fails (a complete order cut anywhere loses a field it announced), and every bit flipped parses or fails without harm;
// what parses is also applied to a model.
void cut_and_flip(TestAllocator& a, const Bytes& order, bool every_prefix_fails = true) {
  rail::WindowOrder o;
  for (size_t n = 0; n < order.size(); ++n) {
    Bytes cut(order.begin(), order.begin() + long(n));
    const rail::ParseStatus s = rail::parse_window_order(view(cut), &o);
    if (every_prefix_fails) CHECK(s == rail::ParseStatus::Corrupt);
  }
  RemoteApps apps(a);
  for (size_t bit = 0; bit < order.size() * 8; ++bit) {
    Bytes flipped = order;
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    if (rail::parse_window_order(view(flipped), &o) == rail::ParseStatus::Ok) {
      if (o.has_icon) {
        List<uint32_t> px(a);
        (void)rail::decode_icon(o.icon, &px);
      }
      (void)apps.window_order(view(flipped));
    }
  }
}

// --- the client's PDUs -----------------------------------------------------------------------------------------------------------------------------

void test_builders(TestAllocator& a) {
  using namespace rail;
  ByteBuffer b(a);
  CHECK(build_handshake(&b, 7601));
  CHECK(bytes(b) == (Bytes{0x05, 0, 8, 0, 0xB1, 0x1D, 0, 0}));
  CHECK(build_client_status(&b, kClientStatusOffered));
  CHECK(get16(b.view().data()) == kClientStatus && get16(b.view().data() + 2) == 8 && get32(b.view().data() + 4) == kClientStatusOffered);

  CHECK(build_exec(&b, kExecExpandWorkingDir | kExecFile, "||notepad", "C:\\", "a.txt"));
  {
    const uint8_t* p = b.view().data();
    CHECK(get16(p) == kExec && get16(p + 2) == b.size());
    CHECK(get16(p + 4) == (kExecExpandWorkingDir | kExecFile));
    CHECK(get16(p + 6) == 18 && get16(p + 8) == 6 && get16(p + 10) == 10);
    CHECK(Bytes(p + 12, p + 30) == utf16("||notepad"));
    CHECK(Bytes(p + 30, p + 36) == utf16("C:\\"));
    CHECK(Bytes(p + 36, p + 46) == utf16("a.txt"));
    CHECK(b.size() == 46);
  }
  // The limits: no program, a program name of 260 characters (520 bytes) but not 261, arguments of 8000 characters but not 8001.
  CHECK(!build_exec(&b, 0, "", "", ""));
  CHECK(build_exec(&b, 0, std::string(260, 'x').c_str(), "", ""));
  CHECK(!build_exec(&b, 0, std::string(261, 'x').c_str(), "", ""));
  CHECK(build_exec(&b, 0, "p", "", std::string(8000, 'y').c_str()));
  CHECK(!build_exec(&b, 0, "p", "", std::string(8001, 'y').c_str()));
  CHECK(!build_exec(&b, 0, "p", std::string(261, 'd').c_str(), ""));

  CHECK(build_sysparam_u8(&b, kSpiSetDragFullWindows, 1));
  CHECK(bytes(b) == (Bytes{0x03, 0, 9, 0, 0x25, 0, 0, 0, 1}));
  CHECK(build_sysparam_rect(&b, kSpiSetWorkArea, Rect{0, 0, 1920, 1040}));
  CHECK(bytes(b) == (Bytes{0x03, 0, 16, 0, 0x2F, 0, 0, 0, 0, 0, 0, 0, 0x80, 0x07, 0x10, 0x04}));
  CHECK(build_sysparam_rect(&b, kSpiTaskbarPos, Rect{-5, 0, 70000, 10}));   // (clamped to 16 bits unsigned)
  CHECK(get16(b.view().data() + 8) == 0 && get16(b.view().data() + 12) == 0xFFFF);
  CHECK(build_high_contrast(&b, kHighContrastAvailable, "HC"));
  CHECK(get16(b.view().data() + 2) == 4 + 12 + 6 && get32(b.view().data() + 4) == kSpiSetHighContrast && get32(b.view().data() + 8) == kHighContrastAvailable &&
        get32(b.view().data() + 12) == 6 && b.view()[20] == 0 && b.view()[21] == 0);

  CHECK(build_activate(&b, 0x1234, true));
  CHECK(bytes(b) == (Bytes{0x02, 0, 9, 0, 0x34, 0x12, 0, 0, 1}));
  CHECK(build_syscommand(&b, 0x1234, kScClose));
  CHECK(bytes(b) == (Bytes{0x04, 0, 10, 0, 0x34, 0x12, 0, 0, 0x60, 0xF0}));
  CHECK(build_sysmenu(&b, 7, -3, 40));
  CHECK(bytes(b) == (Bytes{0x0C, 0, 12, 0, 7, 0, 0, 0, 0xFD, 0xFF, 40, 0}));
  CHECK(build_notify_event(&b, 7, 9, kNinSelect));
  CHECK(bytes(b) == (Bytes{0x06, 0, 16, 0, 7, 0, 0, 0, 9, 0, 0, 0, 0, 4, 0, 0}));
  CHECK(build_window_move(&b, kWindowMove, 7, Rect{-10, 20, 300, 40000}));
  CHECK(bytes(b) == (Bytes{0x08, 0, 16, 0, 7, 0, 0, 0, 0xF6, 0xFF, 20, 0, 0x2C, 0x01, 0xFF, 0x7F}));
  CHECK(build_window_move(&b, kSnapArrange, 7, Rect{0, 0, 10, 10}) && get16(b.view().data()) == kSnapArrange);
  CHECK(build_get_appid(&b, 7));
  CHECK(bytes(b) == (Bytes{0x0E, 0, 8, 0, 7, 0, 0, 0}));
  CHECK(build_u32_order(&b, kLangBarInfo, 0x2));
  CHECK(bytes(b) == (Bytes{0x0D, 0, 8, 0, 2, 0, 0, 0}));
  CHECK(build_language_ime(&b, 2, 0x409, 0x04090409));
  CHECK(b.size() == 48 && get16(b.view().data()) == kLanguageImeInfo && get32(b.view().data() + 4) == 2 && get32(b.view().data() + 8) == 0x409 &&
        get32(b.view().data() + 44) == 0x04090409);
  CHECK(build_compartment(&b, 1, 2, 3, 4));
  CHECK(b.size() == 20 && get32(b.view().data() + 16) == 4);
  CHECK(build_cloak(&b, 7, true));
  CHECK(bytes(b) == (Bytes{0x15, 0, 9, 0, 7, 0, 0, 0, 1}));
  CHECK(strstr(exec_result_text(kExecNotInAllowList), "allow") != nullptr);
  CHECK(strstr(exec_result_text(0x1234), "reason") != nullptr);
}

// --- the orders ------------------------------------------------------------------------------------------------------------------------------

void test_window_orders(TestAllocator& a) {
  using namespace rail;
  WindowOrder o;
  const Bytes created = new_window_order(0x10, 100, 50, 400, 300, "Notepad", 0, 0x16CF0000, 0x00040100);
  CHECK(parse_window_order(view(created), &o) == ParseStatus::Ok);
  CHECK(o.kind == WindowOrder::Kind::Window && o.window_id == 0x10 && o.style == 0x16CF0000 && o.ex_style == 0x00040100 && o.show_state == kShowNormal);
  CHECK(o.title.size() == 14 && o.client_x == 108 && o.client_y == 81 && o.client_width == 384 && o.client_height == 261);
  CHECK(o.margin_left == 4 && o.margin_right == 5 && o.margin_top == 6 && o.margin_bottom == 7 && o.rp_content == 1 && o.root_parent == 0x99);
  CHECK(o.window_x == 100 && o.window_y == 50 && o.client_delta_x == 8 && o.client_delta_y == 31 && o.width == 400 && o.height == 300);
  CHECK(o.window_rect_count == 1 && o.visible_x == 100 && o.visible_y == 50 && o.visible_rect_count == 2 && o.overlay_description.size() == 10);
  const Rect second = rect_at(o.visible_rects, 1, 100, 50);
  CHECK(second.left == 100 && second.top == 200 && second.right == 300 && second.bottom == 350);
  cut_and_flip(a, created);

  // Negative offsets (a window hanging off the screen's left), and a window too large to be one.
  const Bytes left = move_window_order(0x10, -20, -5, 100, 100);
  CHECK(parse_window_order(view(left), &o) == ParseStatus::Ok && o.window_x == -20 && o.window_y == -5);
  CHECK(parse_window_order(view(move_window_order(0x10, 0, 0, 0x8000, 10)), &o) == ParseStatus::Corrupt);
  cut_and_flip(a, left);

  const Bytes gone = deleted_window_order(0x10);
  CHECK(parse_window_order(view(gone), &o) == ParseStatus::Ok && o.kind == WindowOrder::Kind::WindowDeleted && o.window_id == 0x10);
  cut_and_flip(a, gone);

  // No type, two types.
  Bytes none;
  le32(none, kFieldOwner);
  le32(none, 1), le32(none, 2);
  CHECK(parse_window_order(view(none), &o) == ParseStatus::Corrupt);
  Bytes two;
  le32(two, kTypeWindow | kTypeNotify);
  le32(two, 1), le32(two, 2);
  CHECK(parse_window_order(view(two), &o) == ParseStatus::Corrupt);

  // A title longer than 260 characters.
  Bytes long_title;
  le32(long_title, kTypeWindow | kFieldTitle);
  le32(long_title, 1);
  ustr(long_title, std::string(261, 't'));
  CHECK(parse_window_order(view(long_title), &o) == ParseStatus::Corrupt);
  // An odd title size.
  Bytes odd;
  le32(odd, kTypeWindow | kFieldTitle);
  le32(odd, 1);
  le16(odd, 3);
  odd.insert(odd.end(), {'a', 0, 'b'});
  CHECK(parse_window_order(view(odd), &o) == ParseStatus::Corrupt);

  const Bytes icon = window_icon_order(0x10, argb_icon(3, 1), true);
  CHECK(parse_window_order(view(icon), &o) == ParseStatus::Ok && o.kind == WindowOrder::Kind::WindowIcon && o.has_icon && o.icon.cache_entry == 3 &&
        o.icon.cache_id == 1 && o.icon.bpp == 32 && o.icon.width == 2 && o.icon.color.size() == 16 && o.icon.mask.size() == 8);
  cut_and_flip(a, icon);
  const Bytes cached = cached_icon_order(0x10, 3, 1, false);
  CHECK(parse_window_order(view(cached), &o) == ParseStatus::Ok && o.kind == WindowOrder::Kind::WindowCachedIcon && o.cached.cache_entry == 3 &&
        o.cached.cache_id == 1);
  cut_and_flip(a, cached);

  const Bytes tray = notify_order(0x10, 1, "Updates", "Restart", "Restart to finish", true);
  CHECK(parse_window_order(view(tray), &o) == ParseStatus::Ok && o.kind == WindowOrder::Kind::Notify && o.notify_id == 1 && o.version == 4 &&
        o.tip.size() == 14 && o.info_timeout == 10000 && o.info_flags == kBalloonWarning && o.info_title.size() == 14 && o.has_icon);
  cut_and_flip(a, tray);
  Bytes tray_gone;
  le32(tray_gone, kTypeNotify | kStateDeleted);
  le32(tray_gone, 0x10), le32(tray_gone, 1);
  CHECK(parse_window_order(view(tray_gone), &o) == ParseStatus::Ok && o.kind == WindowOrder::Kind::NotifyDeleted);
  cut_and_flip(a, tray_gone);

  const Bytes desk = desktop_order(0x10, {0x10, 0x20});
  CHECK(parse_window_order(view(desk), &o) == ParseStatus::Ok && o.kind == WindowOrder::Kind::Desktop && o.active_window == 0x10 && o.zorder_count == 2);
  cut_and_flip(a, desk);
  Bytes unmonitored;
  le32(unmonitored, kTypeDesktop | kFieldDesktopNone);
  CHECK(parse_window_order(view(unmonitored), &o) == ParseStatus::Ok && o.kind == WindowOrder::Kind::NonMonitoredDesktop);
}

// --- the icons ---------------------------------------------------------------------------------------------------------------------------------

void test_icons(TestAllocator& a) {
  using namespace rail;
  List<uint32_t> px(a);
  WindowOrder o;
  // 32 bits with alpha: the mask is ignored; rows bottom-up.
  const Bytes order = window_icon_order(1, argb_icon(0, 0), false);
  CHECK(parse_window_order(view(order), &o) == ParseStatus::Ok);
  CHECK(decode_icon(o.icon, &px) && px.count() == 4);
  CHECK(px[0] == 0xFFFF0000u && px[1] == 0xFF0000FFu && px[2] == 0x80FF0000u && px[3] == 0xFF00FF00u);

  // 32 bits without alpha: opaque, the mask cuts the transparent pixels (top-left is set in the mask: bottom-up, so the second mask row).
  {
    Bytes color(16, 0x40);
    for (size_t i = 3; i < 16; i += 4) color[i] = 0;
    const Bytes mask = {0x00, 0, 0, 0, 0x80, 0, 0, 0};
    IconInfo info;
    info.bpp = 32, info.width = 2, info.height = 2;
    info.color = view(color), info.mask = view(mask);
    CHECK(decode_icon(info, &px) && px[0] == 0x00404040u && px[1] == 0xFF404040u && px[2] == 0xFF404040u);
  }
  // 24 bits, rows padded to 4 bytes (2 pixels: 6 bytes + 2).
  {
    const Bytes color = {1, 2, 3, 4, 5, 6, 0, 0, 7, 8, 9, 10, 11, 12, 0, 0};
    const Bytes mask = {0x40, 0, 0x00, 0};   // (2-byte rows: the bottom row's second pixel is transparent)
    IconInfo info;
    info.bpp = 24, info.width = 2, info.height = 2;
    info.color = view(color), info.mask = view(mask);
    CHECK(decode_icon(info, &px) && px[0] == 0xFF090807u && px[1] == 0xFF0C0B0Au && px[2] == 0xFF030201u && px[3] == 0x00060504u);
  }
  // 16 bits, 5-5-5.
  {
    const Bytes color = {0x00, 0x7C, 0xE0, 0x03, 0x1F, 0x00, 0x00, 0x00};   // red, green / blue, black (2-pixel rows of 4 bytes)
    IconInfo info;
    info.bpp = 16, info.width = 2, info.height = 2;
    info.color = view(color);
    CHECK(decode_icon(info, &px) && px[0] == 0xFF0000FFu && px[1] == 0xFF000000u && px[2] == 0xFFFF0000u && px[3] == 0xFF00FF00u);
  }
  // 8, 4 and 1 bits through the colour table (an index past it is black).
  {
    const Bytes table = {0x10, 0x20, 0x30, 0, 0xFF, 0xFF, 0xFF, 0};
    const Bytes color8 = {1, 0, 0, 0, 0, 7, 0, 0};
    IconInfo info;
    info.bpp = 8, info.width = 2, info.height = 2;
    info.color = view(color8), info.color_table = view(table);
    CHECK(decode_icon(info, &px) && px[0] == 0xFF302010u && px[1] == 0xFF000000u && px[2] == 0xFFFFFFFFu && px[3] == 0xFF302010u);
    const Bytes color4 = {0x10, 0, 0, 0, 0x01, 0, 0, 0};
    info.bpp = 4, info.color = view(color4);
    CHECK(decode_icon(info, &px) && px[0] == 0xFF302010u && px[1] == 0xFFFFFFFFu && px[2] == 0xFFFFFFFFu && px[3] == 0xFF302010u);
    const Bytes color1 = {0x40, 0, 0, 0, 0x80, 0, 0, 0};
    info.bpp = 1, info.color = view(color1);
    CHECK(decode_icon(info, &px) && px[0] == 0xFFFFFFFFu && px[1] == 0xFF302010u && px[2] == 0xFF302010u && px[3] == 0xFFFFFFFFu);
  }
  // Sizes that do not add up.
  {
    const Bytes color(15, 0);
    IconInfo info;
    info.bpp = 32, info.width = 2, info.height = 2;
    info.color = view(color);
    CHECK(!decode_icon(info, &px));
    const Bytes few(4, 0);
    info.color = view(few);
    CHECK(!decode_icon(info, &px));
    const Bytes full(16, 0), bad_mask(3, 0);
    info.color = view(full), info.mask = view(bad_mask);
    CHECK(!decode_icon(info, &px));
    info.mask = ConstByteView();
    info.width = 0;
    CHECK(!decode_icon(info, &px));
  }
  // A depth that is not one (2 bits), and an icon larger than 256.
  Bytes bad = icon_info(0, 0, 2, 2, 2, {}, {}, Bytes(4, 0));
  CHECK(parse_window_order(view(window_icon_order(1, bad, false)), &o) == ParseStatus::Corrupt);
  Bytes huge = icon_info(0, 0, 32, 257, 1, {}, {}, Bytes(257 * 4, 0));
  CHECK(parse_window_order(view(window_icon_order(1, huge, false)), &o) == ParseStatus::Corrupt);
}

// --- the model -----------------------------------------------------------------------------------------------------------------------------------

int g_wakes = 0;
void woken(void*) { ++g_wakes; }

void test_model(TestAllocator& a) {
  using namespace rail;
  RemoteApps apps(a);
  apps.attach(nullptr, nullptr, woken, nullptr);
  g_wakes = 0;
  CHECK(apps.window_order(view(new_window_order(0x10, 100, 50, 400, 300, "Notepad"))) == ParseStatus::Ok);
  CHECK(apps.window_order(view(new_window_order(0x20, 10, 10, 200, 100, "Find", 0x10, 0x94C80000, 0x00000101))) == ParseStatus::Ok);
  CHECK(g_wakes == 2 && apps.window_count() == 2);
  RemoteWindowInfo info;
  String title(a);
  CHECK(apps.window(0x10, &info, &title) && str(title) == "Notepad" && info.x == 100 && info.width == 400 && info.owner == 0);
  CHECK(apps.window(0x20, &info, nullptr) && info.owner == 0x10);
  CHECK(!apps.window(0x30, &info, nullptr));

  // The order: not listed by the server yet, as made (new ones on top); then the server's z-order (top first).
  List<uint32_t> ids(a);
  apps.windows(&ids);
  CHECK(ids.count() == 2 && ids[0] == 0x10 && ids[1] == 0x20);
  CHECK(apps.window_order(view(desktop_order(0x10, {0x10, 0x20}))) == ParseStatus::Ok);
  apps.windows(&ids);
  CHECK(ids.count() == 2 && ids[0] == 0x20 && ids[1] == 0x10);
  CHECK(apps.active_window() == 0x10);
  bool hooked = false;
  CHECK(apps.monitored(&hooked, nullptr) && hooked);
  CHECK(apps.window(0x10, &info, nullptr) && info.active);

  // The visible parts on the screen.
  List<Rect> parts(a);
  CHECK(apps.visible_parts(0x10, &parts) && parts.count() == 2 && parts[0].left == 100 && parts[0].top == 50 && parts[0].right == 500 && parts[0].bottom == 200 &&
        parts[1].right == 300 && parts[1].bottom == 350);

  // Changes and repaints: taken once.
  List<uint32_t> changed(a);
  List<RemoteApps::Repaint> repaints(a);
  apps.take_changes(&changed, &repaints);
  CHECK(changed.count() == 2 && repaints.count() == 2);
  apps.take_changes(&changed, &repaints);
  CHECK(changed.count() == 0 && repaints.count() == 0);
  // The framebuffer changed under part of the window: that part, in the window's pixels.
  apps.framebuffer_damage(Rect{0, 0, 150, 60});
  apps.take_changes(&changed, &repaints);
  CHECK(repaints.count() == 2);
  for (const RemoteApps::Repaint& r : repaints) {
    if (r.window == 0x10) CHECK(r.dirty.left == 0 && r.dirty.top == 0 && r.dirty.right == 50 && r.dirty.bottom == 10);
    if (r.window == 0x20) CHECK(r.dirty.left == 0 && r.dirty.top == 0 && r.dirty.right == 140 && r.dirty.bottom == 50);
  }

  // Icons: one sent and cached, then used from the cache by another window.
  CHECK(apps.window_order(view(window_icon_order(0x10, argb_icon(3, 1), false))) == ParseStatus::Ok);
  CHECK(apps.window_order(view(cached_icon_order(0x20, 3, 1, true))) == ParseStatus::Ok);
  List<uint32_t> px(a);
  uint32_t w = 0, h = 0;
  CHECK(apps.icon(0x10, false, &px, &w, &h) && w == 2 && h == 2 && px[0] == 0xFFFF0000u);
  CHECK(apps.icon(0x20, true, &px, &w, &h) && w == 2 && px[3] == 0xFF00FF00u);
  CHECK(apps.icon(0x20, false, &px, &w, &h) && w == 2);   // (the other size when the one asked for is missing)
  CHECK(apps.window(0x10, &info, nullptr) && info.icon_serial != 0);
  // A cached icon the server never sent, an icon cache out of range, an icon for a window that does not exist.
  CHECK(apps.window_order(view(cached_icon_order(0x20, 4, 1, false))) == ParseStatus::Corrupt);
  CHECK(apps.window_order(view(cached_icon_order(0x20, 12, 1, false))) == ParseStatus::Corrupt);
  CHECK(apps.window_order(view(cached_icon_order(0x20, 0, 3, false))) == ParseStatus::Corrupt);
  CHECK(apps.window_order(view(window_icon_order(0x99, argb_icon(0, 0), false))) == ParseStatus::Corrupt);

  // Notification icons and their balloon.
  CHECK(apps.window_order(view(notify_order(0x10, 1, "Updates", "Restart", "Restart to finish", true))) == ParseStatus::Ok);
  List<RemoteNotifyIcon> tray(a);
  apps.notify_icons(&tray);
  CHECK(tray.count() == 1 && tray[0].window == 0x10 && tray[0].id == 1 && tray[0].version == 4);
  String tip(a), balloon_title(a), balloon_text(a);
  CHECK(apps.notify_icon(0x10, 1, &tip, &px, &w, &h) && str(tip) == "Updates" && w == 2);
  uint32_t bw = 0, bi = 0, timeout = 0, flags = 0;
  CHECK(apps.take_balloon(&bw, &bi, &balloon_title, &balloon_text, &timeout, &flags) && str(balloon_title) == "Restart" && str(balloon_text) == "Restart to finish" &&
        timeout == 10000 && flags == kBalloonWarning && bw == 0x10 && bi == 1);
  CHECK(!apps.take_balloon(&bw, &bi, &balloon_title, &balloon_text, &timeout, &flags));
  Bytes tray_gone;
  le32(tray_gone, kTypeNotify | kStateDeleted);
  le32(tray_gone, 0x10), le32(tray_gone, 1);
  CHECK(apps.window_order(view(tray_gone)) == ParseStatus::Ok);
  apps.notify_icons(&tray);
  CHECK(tray.count() == 0);

  // Requests: none before the handshake.
  CHECK(!apps.activate(0x10, true));
  CHECK(apps.outgoing_count() == 0);
  apps.handshake(9600, kHandshakeExSnapArrange, true);
  CHECK(apps.handshake_done() && apps.server_build() == 9600 && apps.handshake_flags() == kHandshakeExSnapArrange);
  CHECK(apps.set_program("||calc", "", "", false));
  CHECK(apps.queue_start());
  const uint64_t start = apps.outgoing_count();
  CHECK(start == 12);   // handshake, client status, high contrast, 4 flags, work area, taskbar, display, language, execute
  CHECK(apps.activate(0x10, true) && apps.system_command(0x10, kScMinimize) && apps.system_menu(0x10, 5, 6) && apps.request_app_id(0x10) &&
        apps.set_cloak(0x10, true) && apps.snap_window(0x10, Rect{0, 0, 10, 10}) && apps.send_language_bar(1) && apps.send_compartment(1, 2, 3, 4));
  CHECK(!apps.system_command(0x99, kScClose));       // (no such window)
  CHECK(!apps.notify_event(0x10, 1, kNinSelect));     // (no such icon: it was deleted)
  CHECK(!apps.send_text_scale(100));                  // (the server did not offer it)
  CHECK(apps.outgoing_count() == start + 8);
  ByteBuffer pdu(a);
  CHECK(apps.take_outgoing(&pdu) && get16(pdu.view().data()) == kHandshake);
  CHECK(apps.take_outgoing(&pdu) && get16(pdu.view().data()) == kClientStatus);
  for (int i = 0; i < 9; ++i) CHECK(apps.take_outgoing(&pdu));
  CHECK(get16(pdu.view().data()) == kLanguageImeInfo);
  CHECK(apps.take_outgoing(&pdu) && get16(pdu.view().data()) == kExec);
  CHECK(apps.take_outgoing(&pdu) && get16(pdu.view().data()) == kActivate);
  while (apps.take_outgoing(&pdu)) {}

  // Min Max Info limits the moves; Local Move/Size.
  const int16_t mm[8] = {1920, 1080, 0, 0, 120, 90, 800, 600};
  apps.min_max_info(0x10, mm);
  CHECK(apps.move_window(0x10, Rect{100, 50, 150, 60}));   // too small: the right and bottom edges move out
  CHECK(apps.take_outgoing(&pdu) && get16(pdu.view().data()) == kWindowMove && int16_t(get16(pdu.view().data() + 8)) == 100 &&
        int16_t(get16(pdu.view().data() + 12)) == 220 && int16_t(get16(pdu.view().data() + 14)) == 140);
  CHECK(apps.move_window(0x10, Rect{-900, -900, 500, 350}));   // too large from the top left: the top-left edges move in
  CHECK(apps.take_outgoing(&pdu) && int16_t(get16(pdu.view().data() + 8)) == -300 && int16_t(get16(pdu.view().data() + 10)) == -250);
  apps.local_move_size(0x10, true, kMoveSizeKeyMove, 0, 0);
  uint32_t edge = 0;
  CHECK(apps.take_move_size(&edge) == 0x10 && edge == kMoveSizeMove && apps.moving() == 0x10);
  CHECK(apps.take_move_size(&edge) == 0);
  apps.local_move_size(0x10, false, kMoveSizeKeyMove, 0, 0);
  CHECK(apps.moving() == 0);
  apps.local_move_size(0x10, true, 3, 0, 0);
  CHECK(apps.take_move_size(&edge) == 0x10 && edge == 3);
  apps.local_move_size(0x10, false, 3, 0, 0);

  // The display: queued with the handshake's parameters before it, sent after.
  CHECK(apps.display_changed(Rect{0, 0, 1920, 1080}, Rect{0, 0, 1920, 1040}, Rect{0, 1040, 1920, 1080}));
  CHECK(apps.outgoing_count() == 3);
  while (apps.take_outgoing(&pdu)) {}

  // The graphics pipeline's surfaces: the window's own pixels, scaled when the target differs.
  std::vector<uint32_t> surface(16 * 8, 0x00112233);
  CHECK(apps.graphics_window_update(0x10, ArrayView<const uint32_t>(surface.data(), surface.size()), 16, 8, 4, 16, 8, Rect{0, 0, 8, 4}));
  apps.take_changes(&changed, &repaints);
  CHECK(repaints.count() == 1 && repaints[0].dirty.right == 16 && repaints[0].dirty.bottom == 8);   // (scaled 2x)
  CHECK(apps.window(0x10, &info, nullptr) && info.graphics);
  bool seen = false;
  apps.with_graphics(0x10, [&](ArrayView<const uint32_t> p, uint32_t pw, uint32_t ph, uint32_t tw, uint32_t th) {
    seen = pw == 8 && ph == 4 && tw == 16 && th == 8 && p.size() == 32 && p[0] == 0xFF112233u;
  });
  CHECK(seen);
  CHECK(!apps.graphics_window_update(0x10, ArrayView<const uint32_t>(surface.data(), 10), 16, 8, 4, 8, 4, Rect{0, 0, 8, 4}));   // (too few pixels)
  CHECK(apps.graphics_window_update(0x77, ArrayView<const uint32_t>(surface.data(), surface.size()), 16, 8, 4, 8, 4, Rect{0, 0, 8, 4}));   // (no window)
  apps.graphics_window_unmapped(0x10);
  CHECK(apps.window(0x10, &info, nullptr) && !info.graphics);

  // Cloak hides, Z-Order Sync's marker goes to the bottom, deletion forgets.
  apps.cloak(0x20, true);
  apps.windows(&ids);
  CHECK(ids.count() == 1 && ids[0] == 0x10);
  apps.cloak(0x20, false);
  apps.zorder_marker(0x10);
  apps.windows(&ids);
  CHECK(ids.count() == 2 && ids[0] == 0x10);
  CHECK(apps.window_order(view(deleted_window_order(0x10))) == ParseStatus::Ok);
  CHECK(apps.window_count() == 1 && apps.active_window() == 0);
  apps.windows(&ids);
  CHECK(ids.count() == 1 && ids[0] == 0x20);

  // A new connection forgets the windows; the program is not started twice.
  apps.reset();
  CHECK(apps.window_count() == 0 && !apps.handshake_done());
  RemoteExecResult r;
  r.result = kExecOk;
  const Bytes calc = utf16("||calc");
  apps.exec_result(r, view(calc));
  CHECK(apps.queue_start() && apps.outgoing_count() == 11);
  RemoteExecResult got;
  String exe(a);
  CHECK(apps.exec_answered(&got, &exe) && got.result == kExecOk && str(exe) == "||calc");
  apps.detach();
}

// --- the channel ---------------------------------------------------------------------------------------------------------------------------------

struct FakeHost final : IChannelHost {
  explicit FakeHost(allocators::IAllocator& a) : a(a) {}
  allocators::IAllocator& channel_allocator() override { return a; }
  bool send_channel(uint16_t id, ConstByteView m) override {
    sent.emplace_back(m.data(), m.data() + m.size());
    return id == 1005;
  }
  uint64_t channel_now_ms() override { return 0; }
  bool channel_fail(SessionError e, StringView) override {
    failed = true;
    error = e;
    return false;
  }
  allocators::IAllocator& a;
  std::vector<Bytes> sent;
  bool failed = false;
  SessionError error = SessionError::None;
};

Bytes rail_pdu(uint16_t type, const Bytes& body) {
  Bytes v;
  le16(v, type);
  le16(v, uint32_t(body.size() + 4));
  add(v, body);
  return v;
}

// The server's PDUs of every kind this end reads.
std::vector<Bytes> server_pdus() {
  using namespace rail;
  std::vector<Bytes> all;
  Bytes b;
  le32(b, 9600), le32(b, kHandshakeExSnapArrange | kHandshakeExTextScale);
  all.push_back(rail_pdu(kHandshakeEx, b));
  b.clear();
  le16(b, kExecFile), le16(b, kExecNotInAllowList), le32(b, 0x80070005), le16(b, 0);
  ustr(b, "||paint");
  all.push_back(rail_pdu(kExecResult, b));
  b.clear();
  le32(b, kSpiSetScreenSaveActive), b.push_back(1);
  all.push_back(rail_pdu(kSysParam, b));
  b.clear();
  le32(b, 0x10);
  for (int16_t v : {1920, 1080, 0, 0, 100, 80, 1000, 900}) le16(b, uint16_t(v));
  all.push_back(rail_pdu(kMinMaxInfo, b));
  b.clear();
  le32(b, 0x10), le16(b, 1), le16(b, kMoveSizeMove), le16(b, 30), le16(b, 40);
  all.push_back(rail_pdu(kLocalMoveSize, b));
  b.clear();
  le32(b, 0x10);
  Bytes id = utf16("Microsoft.Paint");
  id.resize(520, 0);
  add(b, id);
  le32(b, 4321);
  Bytes image = utf16("C:\\Windows\\paint.exe");
  image.resize(520, 0);
  add(b, image);
  all.push_back(rail_pdu(kGetAppIdRespEx, b));
  b.resize(4 + 520);
  all.push_back(rail_pdu(kGetAppIdResp, b));
  b.clear();
  le32(b, 0x2);
  all.push_back(rail_pdu(kLangBarInfo, b));
  b.clear();
  le32(b, 1), le32(b, 0x411);
  b.resize(b.size() + 32, 0);
  le32(b, 0xE0010411);
  all.push_back(rail_pdu(kLanguageImeInfo, b));
  b.clear();
  le32(b, 1), le32(b, 9), le32(b, 8), le32(b, 0);
  all.push_back(rail_pdu(kCompartmentInfo, b));
  b.clear();
  le32(b, 0x10);
  all.push_back(rail_pdu(kZOrderSync, b));
  b.push_back(1);
  all.push_back(rail_pdu(kCloak, b));
  b.clear();
  le32(b, 1);
  all.push_back(rail_pdu(kPowerDisplayRequest, b));
  b.clear();
  le32(b, 150);
  all.push_back(rail_pdu(kTextScaleInfo, b));
  b.clear();
  le32(b, 530);
  all.push_back(rail_pdu(kCaretBlinkInfo, b));
  b.clear();
  le32(b, 0), le32(b, 0x10), le32(b, 0);
  all.push_back(rail_pdu(kTaskbarInfo, b));
  return all;
}

void test_channel(TestAllocator& a) {
  using namespace rail;
  {
    FakeHost host(a);
    RemoteApps apps(a);
    CHECK(apps.set_program("||paint", "%USERPROFILE%", "/x", false));
    RailChannel channel(host, apps);
    CHECK(strcmp(channel.channel_name(), "rail") == 0);
    channel.channel_joined(1005);
    CHECK(channel.joined() && !channel.started());
    // A window to aim at (the orders come on the drawing order stream; here straight to the model).
    CHECK(apps.window_order(view(new_window_order(0x10, 0, 0, 300, 200, "Paint"))) == ParseStatus::Ok);
    // The handshake: answered with the start sequence at once.
    const std::vector<Bytes> pdus = server_pdus();
    CHECK(channel.channel_message(view(pdus[0])));
    CHECK(channel.started() && host.sent.size() == 12 && get16(host.sent[0].data()) == kHandshake && get32(host.sent[0].data() + 4) == RailChannel::kBuildNumber);
    CHECK(get16(host.sent[11].data()) == kExec);
    // Everything else, in one message (several PDUs one after another).
    Bytes rest;
    for (size_t i = 1; i < pdus.size(); ++i) add(rest, pdus[i]);
    CHECK(channel.channel_message(view(rest)));
    CHECK(!host.failed);
    RemoteExecResult result;
    String exe(a), app(a), image(a);
    CHECK(apps.exec_answered(&result, &exe) && result.result == kExecNotInAllowList && result.raw == 0x80070005 && str(exe) == "||paint");
    bool secure = true;
    CHECK(apps.screen_saver(&secure) && !secure);
    RemoteWindowInfo info;
    CHECK(apps.window(0x10, &info, nullptr) && info.has_min_max && info.min_track_width == 100 && info.max_track_height == 900 && info.cloaked);
    uint32_t pid = 0;
    CHECK(apps.app_id(0x10, &app, &pid, &image) && str(app) == "Microsoft.Paint" && pid == 0);   // (the plain response came last)
    CHECK(apps.language_bar_status() == 2 && apps.zorder_marker() == 0x10 && apps.display_required() && apps.server_text_scale() == 150 &&
          apps.server_caret_blink() == 530);
    uint32_t profile = 0, language = 0, layout = 0, compartment[4] = {};
    apps.server_language(&profile, &language, &layout);
    apps.server_compartment(compartment);
    CHECK(profile == 1 && language == 0x411 && layout == 0xE0010411 && compartment[1] == 9);
    uint32_t edge = 0;
    CHECK(apps.take_move_size(&edge) == 0x10 && edge == kMoveSizeMove);
    // What the interface queues goes at the next poll.
    CHECK(apps.send_text_scale(125));
    host.sent.clear();
    CHECK(channel.poll() && host.sent.size() == 1 && get16(host.sent[0].data()) == kTextScaleInfo);
    // The extended App Id response.
    CHECK(channel.channel_message(view(pdus[5])));
    CHECK(apps.app_id(0x10, &app, &pid, &image) && pid == 4321 && str(image) == "C:\\Windows\\paint.exe");
    // A PDU of a kind the server does not send.
    CHECK(!channel.channel_message(view(rail_pdu(kExec, Bytes(8, 0)))) && host.failed && host.error == SessionError::Protocol);
  }
  // Each server PDU cut short (its length kept honest, so the body is short) fails as a protocol error; a header cut short too; bits flipped
  // anywhere parse or fail without harm.
  const std::vector<Bytes> pdus = server_pdus();
  for (const Bytes& pdu : pdus) {
    for (size_t n = 0; n < pdu.size(); ++n) {
      FakeHost host(a);
      RemoteApps apps(a);
      CHECK(apps.set_program("x", "", "", false));
      RailChannel channel(host, apps);
      channel.channel_joined(1005);
      Bytes cut(pdu.begin(), pdu.begin() + long(n));
      if (n >= 4) cut[2] = uint8_t(n), cut[3] = uint8_t(n >> 8);
      const bool ok = channel.channel_message(view(cut));
      // (Execute Result's own UNICODE_STRING and the fixed-size PDUs all need every byte; the empty message is nothing at all)
      if (n > 0) CHECK(!ok && host.failed);
    }
    for (size_t bit = 0; bit < pdu.size() * 8; ++bit) {
      FakeHost host(a);
      RemoteApps apps(a);
      CHECK(apps.set_program("x", "", "", false));
      RailChannel channel(host, apps);
      channel.channel_joined(1005);
      Bytes flipped = pdu;
      flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
      (void)channel.channel_message(view(flipped));
      (void)channel.poll();
    }
  }
  // A program too long to start ends the session as unsupported at the handshake.
  {
    FakeHost host(a);
    RemoteApps apps(a);
    CHECK(apps.set_program(std::string(300, 'p').c_str(), "", "", false));
    RailChannel channel(host, apps);
    channel.channel_joined(1005);
    CHECK(!channel.channel_message(view(pdus[0])) && host.error == SessionError::Unsupported);
  }
}

}  // namespace

int main() {
  TestAllocator a;
  printf("builders\n");
  test_builders(a);
  printf("window orders\n");
  test_window_orders(a);
  printf("icons\n");
  test_icons(a);
  printf("model\n");
  test_model(a);
  printf("channel\n");
  test_channel(a);
  CHECK(a.live == 0);
  if (g_failed) {
    printf("RdpRailTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("RdpRailTest: all passed\n");
  return 0;
}
