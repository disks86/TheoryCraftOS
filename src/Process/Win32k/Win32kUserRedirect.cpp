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

#include "Process/Win32k/Win32kUserInternal.hpp"
#include "Utility/ByteStream.hpp"

// Redirection: the kernel's desktop shows every visible top-level window as one of its own windows. A redirected top-level draws (with its whole tree) on a window
// surface of its own, which the desktop copies into its picture as it is; screen coordinates are the desktop's. The desktop draws the caption and frame of a window that
// has a caption (RedirectConfig::frame_border / frame_title), so its surface covers the inside of that frame. Top-levels neither clip nor repaint one another: the desktop
// composites them. The observer (the desktop's bridge) is told of every change of a top-level; what the user does to the desktop's window comes back through
// move_top_level / activate_top_level / command_top_level.
namespace process::win32k::user {

namespace {

State& S() { return state(); }

struct LockGuard {
  ObjectManager* objects;
  LockGuard() : objects(system_objects()) { if (objects) objects->sync().lock(); }
  ~LockGuard() { if (objects) objects->sync().unlock(); }
};

// A top-level window of the desktop (not a message-only window, whose parent is another root).
bool on_desktop(const Window* w) {
  const Desktop* d = default_desktop();
  return w && d && w->parent && w->parent == d->root;
}

bool has_caption_style(const Window* w) { return (w->style & wn::WS_CAPTION) == wn::WS_CAPTION; }

// Every window of a tree, `w` first.
template <typename F>
void each_in_tree(Window* w, F&& f) {
  f(w);
  for (Window* c = w->first_child; c; c = c->next) each_in_tree(c, f);
}

RedirectConfig g_redirect;

}  // namespace

RedirectConfig& redirect_config() { return g_redirect; }

// The desktop draws the frame of a top-level with a caption, unless the program draws its own: its client area (what WM_NCCALCSIZE left) reaches up
// over where the title bar would be (Google Chrome, Edge and other custom-frame programs paint their tabs and caption buttons there). Such a window's
// surface is the whole window.
bool has_frame(const Window* w) {
  if (!has_caption_style(w)) return false;
  if (w->style & wn::WS_MINIMIZE) return true;
  int32_t border = 0, title = 0;
  frame_of(w, &border, &title);
  return client_rect_screen(w).top >= window_rect_screen(w).top + border + title / 2;
}

void frame_of(const Window* top, int32_t* border, int32_t* title) {
  if (top && top->monitor_scale != 0 && g_redirect.border_units != 0) {
    *border = graphics::units_to_device(g_redirect.border_units, top->monitor_scale);
    *title = graphics::units_to_device(g_redirect.border_units + g_redirect.title_units, top->monitor_scale) - *border;
    return;
  }
  *border = g_redirect.frame_border;
  *title = g_redirect.frame_title;
}

bool redirected(const Window* w) { return g_redirect.on && state_or_null() && on_desktop(w); }

Rect surface_rect_screen(const Window* top) {
  Rect r = window_rect_screen(top);
  if (has_frame(top) && !(top->style & wn::WS_MINIMIZE)) {
    int32_t border = 0, title = 0;
    frame_of(top, &border, &title);
    r.left += border;
    r.right -= border;
    r.top += border + title;
    r.bottom -= border;
  }
  if (r.right < r.left) r.right = r.left;
  if (r.bottom < r.top) r.bottom = r.top;
  return r;
}

// The window's surface: the part of it inside the desktop's frame, in device pixels for a DPI-aware window, in its 96-dpi units (the device scale smaller,
// rounded up) for an unaware one (the desktop enlarges it).
Rect surface_rect_in_window_units(const Window* top) {
  const Rect r = surface_rect_screen(top);
  const uint32_t k = window_scale(top);
  if (k == 100) return r;
  return {dpi_down(r.left, k), dpi_down(r.top, k), dpi_down(r.left, k) + graphics::device_to_units_up(r.right - r.left, k),
          dpi_down(r.top, k) + graphics::device_to_units_up(r.bottom - r.top, k)};
}

void sync_surface(Window* top) {
  if (!redirected(top)) return;
  const Rect r = surface_rect_in_window_units(top);
  const uint32_t w = uint32_t(r.right - r.left), h = uint32_t(r.bottom - r.top);
  if (!is_visible(top) || w == 0 || h == 0) return;      // (the surface stays, at its last size, while hidden or minimized)
  if (top->surface == 0) {
    top->surface = gdi::create_window_surface(top->handle, w, h);
  } else {
    uint32_t cw = 0, ch = 0;
    if (gdi::window_surface_size(top->surface, &cw, &ch) && cw == w && ch == h) return;
    gdi::resize_window_surface(top->surface, w, h);
  }
  each_in_tree(top, [](Window* x) { refresh_window_dcs(x); });      // (the DCs of the tree now point at the surface, origins and clips in its coordinates)
  each_in_tree(top, [](Window* x) { if (is_visible(x)) { invalidate_window(x, nullptr, true); x->nc_paint_pending = true; } });      // a new surface is blank: all of it is painted
}

void drop_surface(Window* top) {
  if (top->surface == 0) return;
  gdi::destroy_window_surface(top->surface);
  top->surface = 0;
}

void notify_top_level(const Window* w) {
  if (!g_redirect.on || !g_redirect.observer || !state_or_null() || !w) return;
  const Window* top = w;
  while (top && top->parent && !on_desktop(top)) top = top->parent;
  if (on_desktop(top)) g_redirect.observer->top_level_changed(top->handle);
}

void drag_requested(const Window* top, uint32_t edge) {
  if (g_redirect.on && g_redirect.observer && on_desktop(top)) g_redirect.observer->drag_requested(top->handle, edge);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------
// The desktop's side

void set_redirection(bool on, IWindowObserver* observer, int32_t frame_border, int32_t frame_title, int32_t border_units, int32_t title_units) {
  LockGuard g;
  g_redirect.on = on;
  g_redirect.observer = on ? observer : nullptr;
  if (on) {
    g_redirect.frame_border = frame_border;
    g_redirect.frame_title = frame_title;
    g_redirect.border_units = border_units;
    g_redirect.title_units = title_units;
  }
}

bool top_level_info(uint32_t hwnd, TopLevelInfo* out, WideString* title) {
  LockGuard g;
  *out = TopLevelInfo();
  if (!state_or_null()) return false;
  Window* w = find_window(hwnd);
  if (!on_desktop(w) || w->destroying) return false;
  out->exists = true;
  out->surface_scale = window_scale(w);
  out->monitor_scale = monitor_scale_of(w);
  out->dpi_aware = out->surface_scale == 100;
  out->visible = is_visible(w);
  out->minimized = (w->style & wn::WS_MINIMIZE) != 0;
  out->maximized = (w->style & wn::WS_MAXIMIZE) != 0;
  out->caption = has_frame(w);
  out->sizable = (w->style & wn::WS_THICKFRAME) != 0;
  out->minimize_box = (w->style & 0x00020000u) != 0 && (w->style & wn::WS_SYSMENU);      // WS_MINIMIZEBOX (shares its bit with WS_GROUP on a top-level)
  out->maximize_box = (w->style & 0x00010000u) != 0 && (w->style & wn::WS_SYSMENU);      // WS_MAXIMIZEBOX (shares its bit with WS_TABSTOP)
  out->tool = (w->ex_style & wn::WS_EX_TOOLWINDOW) != 0;
  out->topmost = (w->ex_style & wn::WS_EX_TOPMOST) != 0;
  out->popup = (w->style & wn::WS_POPUP) != 0;
  out->no_activate = (w->ex_style & wn::WS_EX_NOACTIVATE) != 0;
  out->active = foreground_window() == hwnd;
  out->window = window_rect_screen(w);
  out->surface = surface_rect_screen(w);
  out->surface_id = w->surface;
  out->owner = w->owner ? w->owner->handle : 0;
  const uint64_t icon = w->icon_small ? w->icon_small : w->icon_big ? w->icon_big : w->cls ? (w->cls->icon_small ? w->cls->icon_small : w->cls->icon) : 0;
  out->icon = uint32_t(icon);
  out->pid = w->pid;
  if (title) {
    title->clear();
    title->append(w->text.view());
  }
  return true;
}

void top_levels(List<uint32_t>* out) {
  LockGuard g;
  out->clear();
  if (!g_redirect.on || !state_or_null()) return;
  const Desktop* d = default_desktop();
  if (!d || !d->root) return;
  for (Window* c = d->root->first_child; c; c = c->next) if (is_visible(c) && !c->destroying) out->push_back(c->handle);
}

bool move_top_level(uint32_t hwnd, const gdi::Rect& r) {
  LockGuard g;
  if (!state_or_null()) return false;
  Window* w = find_window(hwnd);
  if (!on_desktop(w)) return false;
  if (rect_equal(window_rect_screen(w), r)) return true;
  const int32_t cx = r.right - r.left, cy = r.bottom - r.top;
  if (cx < 0 || cy < 0 || cx > 0xFFFF || cy > 0xFFFF || r.left < -32768 || r.left > 32767 || r.top < -32768 || r.top > 32767) return false;
  const uint64_t packed = uint64_t(uint16_t(int16_t(r.left))) | uint64_t(uint16_t(int16_t(r.top))) << 16 | uint64_t(uint16_t(cx)) << 32 | uint64_t(uint16_t(cy)) << 48;
  return post_message(hwnd, 0x112 /* WM_SYSCOMMAND */, kScTcosPlace, packed);
}

uint64_t top_level_process(uint32_t hwnd) {
  LockGuard g;
  if (!state_or_null()) return 0;
  const Window* w = find_window(hwnd);
  return w ? w->pid : 0;
}

bool activate_top_level(uint32_t hwnd) {
  LockGuard g;
  if (!state_or_null()) return false;
  if (hwnd == 0) {
    clear_foreground_internal();
    return true;
  }
  Window* w = find_window(hwnd);
  if (!on_desktop(w)) return false;
  if (foreground_window() == hwnd) return true;
  return set_foreground_internal(w);
}

void pointer_cursor(PointerCursor* out) {
  LockGuard g;
  *out = PointerCursor();
  if (!state_or_null()) return;
  if (user_misc::cursor_show_count() < 0) { out->hidden = true; return; }
  uint32_t hit = 0;
  const Window* w = window_under_cursor(&hit);
  if (!w) return;
  switch (hit) {      // the borders of a window that draws them itself: the sizing arrows (OCR_SIZEWE, OCR_SIZENS, OCR_SIZENWSE, OCR_SIZENESW)
    case 10: case 11: out->system_id = 32644; return;
    case 12: case 15: out->system_id = 32645; return;
    case 13: case 17: out->system_id = 32642; return;
    case 14: case 16: out->system_id = 32643; return;
    default: break;
  }
  uint32_t cursor = 0;
  if (!user_misc::thread_cursor(w->thread, &cursor)) cursor = w->cls ? uint32_t(w->cls->cursor) : 0;      // (the class cursor, as WM_SETCURSOR's default sets it)
  else if (cursor == 0) { out->hidden = true; return; }      // SetCursor(NULL)
  out->cursor = cursor;
}

bool cursor_picture(uint32_t cursor, uint32_t* system_id, List<uint32_t>* argb, uint32_t* width, uint32_t* height, int32_t* hot_x, int32_t* hot_y) {
  LockGuard g;
  return user_misc::cursor_picture(cursor, system_id, argb, width, height, hot_x, hot_y);
}

uint32_t top_level_monitor_scale_locked(uint32_t hwnd) {
  Window* w = state_or_null() ? find_window(hwnd) : nullptr;
  return w ? monitor_scale_of(w) : device_scale_locked();
}

uint32_t top_level_surface_scale_locked(uint32_t hwnd) {
  Window* w = state_or_null() ? find_window(hwnd) : nullptr;
  return w ? window_scale(w) : 100;
}

uint32_t top_level_surface_locked(uint32_t hwnd) {
  if (!state_or_null()) return 0;
  const Window* w = find_window(hwnd);
  return on_desktop(w) ? w->surface : 0;
}

SurfaceBlendInfo top_level_surface_blend_locked(uint32_t hwnd) {
  SurfaceBlendInfo out;
  if (!state_or_null()) return out;
  const Window* w = find_window(hwnd);
  if (!w || !(w->ex_style & wn::WS_EX_LAYERED)) return out;
  if (w->layered_updated) {
    out.mode = w->layered_per_pixel ? SurfaceBlend::PerPixelAlpha : SurfaceBlend::Opaque;
    return out;
  }
  if (w->layered_flags == 0) {
    out.mode = SurfaceBlend::Hidden;
    return out;
  }
  out.keyed = (w->layered_flags & 1) != 0;      // LWA_COLORKEY
  out.key = ((w->layered_key & 0xFF) << 16) | (w->layered_key & 0xFF00) | ((w->layered_key >> 16) & 0xFF);      // (COLORREF 0x00BBGGRR)
  out.alpha = (w->layered_flags & 2) ? w->layered_alpha : 255;      // LWA_ALPHA
  out.mode = (out.keyed || out.alpha < 255) ? SurfaceBlend::Attributes : SurfaceBlend::Opaque;
  return out;
}

bool window_redirected_locked(uint32_t hwnd) {
  if (!state_or_null()) return false;
  const Window* w = find_window(hwnd);
  while (w && w->parent && !on_desktop(w)) w = w->parent;
  return redirected(w);
}

bool window_picture_place_locked(uint32_t hwnd, uint32_t* top_out, uint32_t* surface, gdi::Rect* client) {
  if (!state_or_null()) return false;
  Window* w = find_window(hwnd);
  if (!w) return false;
  Window* top = w;
  while (top->parent && !on_desktop(top)) top = top->parent;
  if (!redirected(top) || !is_visible(w) || (top->style & wn::WS_MINIMIZE)) return false;
  const Window* mixed = dpi_drawing_root(w);
  if (mixed && mixed != top && mixed->dpi_mixed) return false;
  if (top_level_surface_blend_locked(top->handle).mode != SurfaceBlend::Opaque) return false;
  sync_surface(top);
  if (!top->surface) return false;
  const uint32_t k = window_scale(top);
  const Rect origin = surface_rect_in_window_units(top);
  const Rect c = dpi_down(client_rect_screen(w), k);
  *client = Rect{c.left - origin.left, c.top - origin.top, c.right - origin.left, c.bottom - origin.top};
  *top_out = top->handle;
  *surface = top->surface;
  return client->right > client->left && client->bottom > client->top;
}

bool present_to_window_locked(uint32_t hwnd, ConstByteView pixels, uint32_t width, uint32_t height, uint32_t pitch, bool rgba) {
  if (!state_or_null()) return false;
  Window* w = find_window(hwnd);
  if (!w) return false;
  Window* top = w;
  while (top->parent && !on_desktop(top)) top = top->parent;
  if (!redirected(top)) return false;
  if (!is_visible(w) || (top->style & wn::WS_MINIMIZE)) return true;      // (nothing shows: the frame is dropped, as a hidden window's would be)
  // the surface the window's tree draws on: the top-level's, or a mixed DPI child's own (in its units: win32k scales it into the top-level's)
  Window* mixed = dpi_drawing_root(w);
  if (!mixed || mixed == top || !mixed->dpi_mixed) mixed = nullptr;
  uint32_t target = 0, k = 100;
  Rect origin;
  if (mixed) {
    sync_mixed_surface(mixed);
    target = mixed->child_surface;
    k = window_scale(mixed);
    origin = mixed_rect_units(mixed);
  } else {
    sync_surface(top);
    target = top->surface;
    k = window_scale(top);      // (an unaware window's surface is in its units)
    origin = surface_rect_in_window_units(top);
  }
  uint32_t sw = 0, sh = 0;
  const ByteView surface = gdi::window_surface_bytes(target, &sw, &sh);
  if (surface.empty()) return true;
  // the client area in surface coordinates (clipped to the surface); the picture is stretched over it (nearest pixel), or copied a row at a time when the sizes agree
  const Rect client = dpi_down(client_rect_screen(w), k);
  const int64_t cw = int64_t{client.right} - client.left, ch = int64_t{client.bottom} - client.top;
  const int64_t cx = int64_t{client.left} - origin.left, cy = int64_t{client.top} - origin.top;
  if (cw <= 0 || ch <= 0 || width == 0 || height == 0 || pitch < uint64_t{width} * 4) return true;
  const int64_t x0 = cx < 0 ? -cx : 0, y0 = cy < 0 ? -cy : 0;
  const int64_t x1 = cx + cw > int64_t{sw} ? int64_t{sw} - cx : cw, y1 = cy + ch > int64_t{sh} ? int64_t{sh} - cy : ch;
  if (x1 <= x0 || y1 <= y0) return true;
  const bool same_size = cw == int64_t{width} && ch == int64_t{height};
  const uint64_t n = uint64_t(x1 - x0);
  for (int64_t y = y0; y < y1; ++y) {
    ByteView dst;
    if (!surface.try_subview((uint64_t(cy + y) * sw + uint64_t(cx + x0)) * 4, n * 4, &dst)) break;
    const uint64_t sy = same_size ? uint64_t(y) : uint64_t(y) * height / uint64_t(ch);
    ConstByteView row;
    if (!pixels.try_subview(sy * pitch, uint64_t{width} * 4, &row)) break;
    if (same_size && !rgba) {      // (B, G, R, A: the surface's own order, one copy per row)
      dst.copy_from(row.subview(uint64_t(x0) * 4, n * 4));
      continue;
    }
    for (uint64_t i = 0; i < n; ++i) {
      const uint64_t sx = same_size ? uint64_t(x0) + i : (uint64_t(x0) + i) * width / uint64_t(cw);
      const ConstByteView p = row.subview(sx * 4, 4);
      dst[i * 4] = rgba ? p[2] : p[0];
      dst[i * 4 + 1] = p[1];
      dst[i * 4 + 2] = rgba ? p[0] : p[2];
      dst[i * 4 + 3] = p[3];
    }
  }
  gdi::window_surface_damaged(target, gdi::Rect{int32_t(cx + x0), int32_t(cy + y0), int32_t(cx + x1), int32_t(cy + y1)});
  return true;
}

bool command_top_level(uint32_t hwnd, uint32_t sc) {
  LockGuard g;
  if (!state_or_null()) return false;
  Window* w = find_window(hwnd);
  if (!on_desktop(w)) return false;
  return post_message(hwnd, 0x112 /* WM_SYSCOMMAND */, sc, 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------
// Files dropped by the desktop

namespace {
constexpr uint32_t kWsExAcceptFiles = 0x10, kWmDropFiles = 0x233;
constexpr uint32_t kMaxDrops = 16;                // (drops nobody collected: the oldest goes)
constexpr uint64_t kMaxDropChars = 1u << 20;
constexpr uint32_t kDropFilesHeader = 20;         // sizeof(DROPFILES) on x64: DWORD pFiles; POINT pt; BOOL fNC; BOOL fWide
}  // namespace

bool drop_target(uint32_t top_level, int32_t x, int32_t y, DropTarget* out) {
  LockGuard g;
  *out = DropTarget();
  if (!state_or_null()) return false;
  Window* top = find_window(top_level);
  if (!on_desktop(top) || !is_visible(top)) return false;
  Window* w = window_at_point(x, y, true, 0);
  if (!w || top_level_of(w) != top) return false;
  while (w && !(w->ex_style & kWsExAcceptFiles) && w != top) w = w->parent;
  if (!w || !(w->ex_style & kWsExAcceptFiles) || (w->style & wn::WS_DISABLED)) return false;
  const Rect c = client_rect_screen(w);
  out->hwnd = w->handle;
  out->x = dpi_down(x - c.left, window_scale(w));      // (DROPFILES.pt in the window's coordinates)
  out->y = dpi_down(y - c.top, window_scale(w));
  out->non_client = !rect_contains(c, x, y);
  return true;
}

bool drop_files(const DropTarget& target, ArrayView<const char16_t> names) {
  LockGuard g;
  if (!state_or_null() || names.size() < 2 || names.size() > kMaxDropChars || names[names.size() - 1] != 0 || names[names.size() - 2] != 0) return false;
  State& s = S();
  Window* w = find_window(target.hwnd);
  if (!w) return false;
  uint32_t count = 0;
  DropRecord* oldest = nullptr;
  for (DropRecord& r : s.drops) {
    ++count;
    if (!oldest || r.ticket < oldest->ticket) oldest = &r;
  }
  if (count >= kMaxDrops && oldest) s.drops.erase(oldest);
  DropRecord* r = s.drops.emplace(s.alloc);
  if (!r) return false;
  if (!r->names.reserve(names.size())) [[unlikely]] {
    s.drops.erase(r);
    return false;
  }
  for (char16_t c : names) r->names.push_back(c);
  r->ticket = s.next_drop++;
  if (s.next_drop == 0) s.next_drop = 1;
  r->pid = w->pid;
  r->x = target.x;
  r->y = target.y;
  r->non_client = target.non_client;
  if (!post_message(target.hwnd, kWmDropFiles, r->ticket, kDropTicketMark)) {
    s.drops.erase(r);
    return false;
  }
  return true;
}

uint64_t take_drop(uint64_t pid, uint32_t ticket, ByteView out) {
  State* s = state_or_null();
  if (!s) return 0;
  for (DropRecord& r : s->drops) {
    if (r.ticket != ticket || r.pid != pid) continue;
    const uint64_t size = kDropFilesHeader + r.names.count() * 2;
    if (out.empty()) return size;
    if (out.size() != size) return 0;
    ByteWriter wr(out);
    wr.le32(kDropFilesHeader);
    wr.le32(uint32_t(r.x));
    wr.le32(uint32_t(r.y));
    wr.le32(r.non_client ? 1 : 0);
    wr.le32(1);      // fWide
    for (char16_t c : r.names.view()) wr.le16(c);
    s->drops.erase(&r);
    return size;
  }
  return 0;
}

}  // namespace process::win32k::user
