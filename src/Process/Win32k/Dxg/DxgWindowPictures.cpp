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

// The window pictures (Win32kWindowPictures.hpp): which image each window of the desktop shows over its client area, and the fence that says a new frame of
// it has been drawn. One picture for a top-level window - that of the window presented into last, itself or a child. All of it under the system lock; the
// kernel's lock is taken inside it (the order of a present: system, session, kernel).
#include <new>
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "Process/Win32k/Dxg/DxgInternal.hpp"
#include "Process/Win32k/Win32kGdi.hpp"
#include "Process/Win32k/Win32kUser.hpp"
#include "Process/Win32k/Win32kUserMisc.hpp"
#include "Process/Win32k/Win32k.hpp"
#include "Process/Win32k/Win32kWindowPictures.hpp"
#include "WebGl/Accelerator.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace process::win32k::pictures {

namespace {

namespace status = dxgk::status;

struct Picture {
  uint32_t top = 0;        // the top-level window whose surface it lies over (0: a free entry)
  uint32_t window = 0;     // the window presented into: its client area is where the picture shows
  uint32_t surface = 0;    // the top-level's surface, marked pictured
  uint64_t pid = 0;
  dxgk::Kernel* kernel = nullptr;
  dxgk::Handle source = 0, fence_handle = 0;      // (the program's handles: the same ones again need no new export)
  SharedPointer<dxgk::ExportedAllocation> image;
  SharedPointer<dxgk::ExportedSync> fence;        // raised by the program's queue after each frame's copy into the image; none: every present is a frame
  uint64_t reported = 0;                          // the fence's value the desktop was last told of
  bool fresh = false;                             // presented since the desktop was last told (a picture without a fence, or a new one)
  bool rgba = false;
  bool leaving = false;                           // its window went: told to the desktop (take_changed_locked), which reads it into the surface (read_gone)
};

constexpr uint32_t kPictures = 64;
alignas(Picture) unsigned char g_memory[sizeof(Picture) * kPictures];
bool g_made = false;
uint64_t g_in_place = 0, g_from_cpu = 0;      // (atomic: counts() is read without the lock)

// The table: made on first use (the kernel runs no constructors of globals). Safe: g_memory is aligned and large enough for kPictures of them, and they are
// never destroyed (a free entry is a default one).
ArrayView<Picture> table() {
  Picture* first = reinterpret_cast<Picture*>(g_memory);
  if (!g_made) {
    for (uint32_t i = 0; i < kPictures; ++i) new (&first[i]) Picture();
    g_made = true;
  }
  return ArrayView<Picture>(first, kPictures);
}

Picture* find(uint32_t top) {
  if (top == 0) return nullptr;
  for (Picture& p : table())
    if (p.top == top) return &p;
  return nullptr;
}

void drop(Picture& p) {
  if (p.surface) gdi::set_window_surface_pictured(p.surface, false);
  p = Picture();      // (the exports go: with the system lock, not the kernel's)
}

// A picture's pixels, read from the graphics device: what a present that copies would have put into the window's surface. Reading waits for the device and
// needs no lock; putting them into the surface (put_locked) needs the system lock. An export's pixels are read in place and must be given back (done()).
struct Fetched {
  ConstByteView data;         // the pixels: the export's own memory
  uint32_t width = 0, height = 0, pitch = 0;
  bool rgba = false;
  dxgk::Kernel* kernel = nullptr;                    // an export is being read: until done()
  SharedPointer<dxgk::ExportedAllocation> image;
  bool ok = false;
};

void fetch(const SharedPointer<dxgk::ExportedAllocation>& image, dxgk::Kernel* kernel, bool rgba, Fetched* out) {
  if (!image || !kernel) return;
  dxgk::LockResult view;
  if (kernel->read_export(*image, &view) != status::kSuccess) return;
  const dxgk::ExportInfo& info = dxgk::export_info(*image);
  out->data = view.data;
  out->width = info.desc.width;
  out->height = info.desc.height;
  out->pitch = view.pitch;
  out->rgba = rgba;
  out->kernel = kernel;
  out->image = image;
  out->ok = true;
}

void put_locked(uint32_t window, const Fetched& f) {
  if (!f.ok) return;
  user::present_to_window_locked(window, f.data, f.width, f.height, f.pitch, f.rgba);
  __atomic_add_fetch(&g_from_cpu, 1, __ATOMIC_RELAXED);
}

void done(Fetched& f) {
  if (f.kernel && f.image) f.kernel->end_read_export(*f.image);
  f.kernel = nullptr;
  f.image.reset();
}

// The picture's pixels into the window's surface, with the system lock held throughout (GDI is about to use the surface, or the window is going).
void read_into_surface(Picture& p) {
  Fetched f;
  fetch(p.image, p.kernel, p.rgba, &f);
  put_locked(p.window, f);
  done(f);
}

}  // namespace

uint32_t present_locked(dxgk::Kernel& kernel, uint64_t pid, dxgk::Handle source, dxgk::Handle fence, uint32_t window) {
  uint32_t top = 0, surface = 0;
  gdi::Rect client;
  if (!user::window_picture_place_locked(window, &top, &surface, &client)) return kStatusNotSupported;
  Picture* p = find(top);
  // (the picture the window has already, of the same image: what the image is was asked when it became the window's - asking again for every frame took the
  // Direct3D kernel's lock, which the worker has while it runs a stream's slice, and a game's thread stood there for a sixth of its frame)
  const bool same = p && p->top == top && p->pid == pid && p->kernel == &kernel && p->source == source && p->image;
  uint32_t st = status::kSuccess;
  bool rgba = same && p->rgba;
  if (!same) {
    dxgk::AllocationInfo info;
    st = kernel.query_allocation(pid, source, &info);
    if (st != status::kSuccess) [[unlikely]] return st;
    const dxgk::Format f = info.desc.format;
    if (!dxgk::is_plain_bgra(f) && !dxgk::is_rgba_order(f) && f != dxgk::Format::X8R8G8B8) return kStatusNotSupported;
    if (!(info.desc.flags & dxgk::kAllocTexture) || !(info.desc.flags & dxgk::kAllocRenderTarget)) return kStatusNotSupported;
    rgba = dxgk::is_rgba_order(f);
  }
  if (!p)
    for (Picture& free : table())
      if (free.top == 0) {
        p = &free;
        break;
      }
  if (!p) return kStatusNotSupported;      // (more windows with pictures than the table has room for: this one is shown through its surface)
  if (p->top != top || p->pid != pid || p->kernel != &kernel || p->source != source || !p->image) {
    SharedPointer<dxgk::ExportedAllocation> image;
    st = kernel.export_allocation(pid, source, &image);
    if (st != status::kSuccess || !image) {
      if (p->top) drop(*p);
      return st == status::kSuccess ? kStatusNoMemory : kStatusNotSupported;      // (not an image the desktop can take: shown through the surface)
    }
    if (p->top) drop(*p);
    p->image = util::move(image);
    p->source = source;
    p->fresh = true;
  }
  if (p->fence_handle != fence || (fence && !p->fence)) {
    SharedPointer<dxgk::ExportedSync> exported;
    if (fence && (kernel.export_sync(pid, fence, &exported) != status::kSuccess || !exported)) {
      drop(*p);
      return kStatusInvalidParameter;
    }
    p->fence = util::move(exported);
    p->fence_handle = fence;
    p->fresh = true;
  }
  if (!p->fence) p->fresh = true;
  p->top = top;
  p->window = window;
  p->surface = surface;
  p->pid = pid;
  p->kernel = &kernel;
  p->rgba = rgba;
  p->leaving = false;      // (shown again before the desktop read it back: it stays)
  gdi::set_window_surface_pictured(surface, true);
  return status::kSuccess;
}

bool lend_locked(uint32_t top, uint32_t surface_w, uint32_t surface_h, Lent* out) {
  *out = Lent();
  Picture* p = find(top);
  if (!p) return false;
  uint32_t now_top = 0, surface = 0;
  gdi::Rect client;
  if (!user::window_picture_place_locked(p->window, &now_top, &surface, &client) || now_top != top) return false;      // (take_changed_locked drops it)
  if (client.right <= client.left || client.bottom <= client.top) return false;
  out->image = p->image;
  out->kernel = p->kernel;
  out->rgba = p->rgba;
  out->left = client.left;
  out->top = client.top;
  out->width = uint32_t(client.right - client.left);
  out->height = uint32_t(client.bottom - client.top);
  out->covers = client.left <= 0 && client.top <= 0 && client.right >= int32_t(surface_w) && client.bottom >= int32_t(surface_h);
  return out->valid();
}

Drawn draw_lent(const Lent& lent, graphics::IRenderer2D& renderer, int32_t x, int32_t y) {
  const graphics::Rect2D place{x + lent.left, y + lent.top, lent.width, lent.height};
  bool drawn = false;
  if (lent.image && lent.kernel) {
    dxgk::AcquiredImage image;
    const dxgk::NtStatus acquired = lent.kernel->acquire_export_image(*lent.image, &image, false);
    if (acquired == status::kGraphicsAllocationBusy) return Drawn::NotYet;      // (its first frame is still queued: the fence says when it was drawn)
    if (acquired == status::kSuccess) {
      const dxgk::ExportInfo& info = dxgk::export_info(*lent.image);
      const graphics::Rect2D whole{0, 0, info.desc.width, info.desc.height};
      renderer.set_blend(graphics::BlendMode::Replace);
      drawn = lent.width == info.desc.width && lent.height == info.desc.height
                  ? renderer.draw_device_image(*image.device, *image.image, whole, place.x, place.y)
                  : renderer.draw_device_image_scaled(*image.device, *image.image, whole, place, graphics::ImageFilter::Bilinear);
      renderer.set_blend(graphics::BlendMode::Alpha);
      lent.kernel->release_export_image(*lent.image);
    }
  }
  if (!drawn) return Drawn::Refused;
  __atomic_add_fetch(&g_in_place, 1, __ATOMIC_RELAXED);
  return Drawn::Yes;
}

void read_refused(uint32_t top, const Lent& lent) {
  Fetched f;
  fetch(lent.image, lent.kernel, lent.rgba, &f);      // (waits for the device: before the lock is taken)
  {
    user_misc::SystemLock lock;
    Picture* p = find(top);
    // (the program may have presented another image, or the window lost its picture, while the desktop drew without the lock: that one is not this one)
    if (p && p->image.get() == lent.image.get()) {
      put_locked(p->window, f);
      drop(*p);
    }
  }
  done(f);
}

void materialize_locked(uint32_t top) {
  Picture* p = find(top);
  if (!p) return;
  read_into_surface(*p);
  drop(*p);
}

void read_gone(const Gone& gone) {
  Fetched f;
  fetch(gone.lent.image, gone.lent.kernel, gone.lent.rgba, &f);      // (waits for the device: before the lock is taken)
  {
    user_misc::SystemLock lock;
    Picture* p = find(gone.top);
    // (presented into again meanwhile, read by GDI, or its program ended: then it is not this one any more, or not leaving)
    if (p && p->leaving && p->image.get() == gone.lent.image.get()) {
      put_locked(p->window, f);
      drop(*p);
    }
  }
  done(f);
}

uint32_t take_changed_locked(ArrayView<uint32_t> tops, ArrayView<Gone> gone, uint32_t* gone_count) {
  uint32_t n = 0, g = 0;
  for (Picture& p : table()) {
    if (p.top == 0) continue;
    uint32_t top = 0, surface = 0;
    gdi::Rect client;
    if (!user::window_picture_place_locked(p.window, &top, &surface, &client) || top != p.top) {
      // (the window went, hid, or is drawn another way now: what it showed last goes into its surface, if it still has one - read from the device by the
      // caller, once it has let go of the lock)
      if (p.leaving || g == gone.size()) continue;      // (being read; or told by the next call)
      p.leaving = true;
      Gone& out = gone[g++];
      out = Gone();
      out.top = p.top;
      out.lent.image = p.image;
      out.lent.kernel = p.kernel;
      out.lent.rgba = p.rgba;
      continue;
    }
    p.leaving = false;      // (back where it was before it was read)
    if (surface != p.surface) {      // (the surface was made again: the mark with it)
      p.surface = surface;
      gdi::set_window_surface_pictured(surface, true);
    }
    const uint64_t value = p.fence ? dxgk::exported_sync_value(*p.fence) : 0;
    if (!p.fresh && value == p.reported) continue;
    if (n == tops.size()) continue;      // (told by the next call)
    p.fresh = false;
    p.reported = value;
    tops[n++] = p.top;
  }
  *gone_count = g;
  return n;
}

void process_exited_locked(uint64_t pid) {
  if (!g_made) return;
  for (Picture& p : table())
    if (p.top && p.pid == pid) drop(p);
}

namespace {
bool present_gl_picture(uint64_t pid, uint64_t window, uint32_t source, uint32_t fence) {
  if (window == 0 || window > 0xFFFFFFFFu) return false;
  dxgk::Kernel* kernel = dxgk::system_kernel();
  if (!kernel) return false;
  user_misc::SystemLock system;
  return present_locked(*kernel, pid, source, fence, static_cast<uint32_t>(window)) == status::kSuccess;
}
}  // namespace

void install_gl_present() { webgl::set_window_picture_present(&present_gl_picture); }

Counts counts() {
  Counts c;
  c.in_place = __atomic_load_n(&g_in_place, __ATOMIC_RELAXED);
  c.from_cpu = __atomic_load_n(&g_from_cpu, __ATOMIC_RELAXED);
  return c;
}

}  // namespace process::win32k::pictures
