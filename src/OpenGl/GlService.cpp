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

#include "OpenGl/GlService.hpp"

namespace opengl {

namespace {
GlService* g_service = nullptr;
}

void set_system_gl(GlService* service) { g_service = service; }
GlService* system_gl() { return g_service; }

GlService::Context* GlService::Process::find(uint32_t handle) {
  for (auto& c : contexts) if (c && c->handle == handle) return c.get();
  return nullptr;
}
GlService::Context* GlService::Process::current(uint64_t thread) {
  for (auto& c : contexts) if (c && c->thread == thread) return c.get();
  return nullptr;
}
GlService::Surface* GlService::Process::surface(uint64_t window) {
  for (auto& s : surfaces) if (s && s->window == window) return s.get();
  return nullptr;
}

SharedPointer<GlService::Process> GlService::process(uint64_t pid, bool create) {
  const uint32_t hash = process_hash(pid);
  SharedPointer<Process> found = processes_.find(hash, [pid](const network::SocketKey&, const Process& process) { return process.pid == pid; });
  if (found || !create) return found;
  kernel::ScopedMutex g(lock_);
  found = processes_.find(hash, [pid](const network::SocketKey&, const Process& process) { return process.pid == pid; });
  if (found) return found;
  SharedPointer<Process> made = SharedPointer<Process>::make(a_, a_);
  if (!made) return made;
  made->pid = pid;
  network::SocketKey key;
  key.local_port = static_cast<uint16_t>(pid);
  key.remote_port = static_cast<uint16_t>(pid >> 16);
  if (!processes_.insert(hash, key, made)) [[unlikely]] return SharedPointer<Process>();
  return made;
}

GlStatus GlService::create_context(uint64_t pid, const ContextRequest& request, uint32_t* handle) {
  SharedPointer<Process> p = process(pid, true);
  if (!p) [[unlikely]] return GlStatus::NoMemory;
  kernel::ScopedMutex g(p->lock);
  SharedPointer<ShareGroup> group;
  if (request.share) {
    Context* other = p->find(request.share);
    if (!other) [[unlikely]] return GlStatus::InvalidHandle;
    group = other->group;
  } else {
    group = SharedPointer<ShareGroup>::make(a_, a_);
  }
  if (!group) [[unlikely]] return GlStatus::NoMemory;
  UniquePointer<Context> c = UniquePointer<Context>::make(a_);
  if (!c) [[unlikely]] return GlStatus::NoMemory;
  ContextConfig config;
  config.major = request.major;
  config.minor = request.minor;
  config.core_profile = request.core_profile;
  config.forward_compatible = request.forward_compatible;
  config.debug = request.debug;
  config.es = request.es;
  if (config.es) {      // (every ES context is 3.0, which runs ES 2.0 programs too)
    config.major = 3;
    config.minor = 0;
  }
  c->api = UniquePointer<GlApi>::make(a_, a_, *group, config);
  if (!c->api) [[unlikely]] return GlStatus::NoMemory;
  if (memory_budget_) c->api->set_memory_budget(memory_budget_);
  c->group = group;
  c->request = request;
  c->handle = p->next_handle++;
  *handle = c->handle;
  if (!p->contexts.push_back(static_cast<UniquePointer<Context>&&>(c))) [[unlikely]] return GlStatus::NoMemory;
  return GlStatus::Ok;
}

GlStatus GlService::bind_context(uint64_t pid, uint32_t handle, uint64_t device, uint64_t context) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  Context* c = p->find(handle);
  if (!c || !c->api) [[unlikely]] return GlStatus::InvalidHandle;
  c->dxg_device = device;
  c->dxg_context = context;
  if (webgl::IAccelerator* acc = webgl::accelerator()) {
    if (webgl::IAccelerator* bound = acc->bind_transport_context(pid, device, context)) {
      c->transport_accelerator = bound;
      c->api->set_accelerator(bound);
      c->api->surface_changed();      // (a surface already current on the context takes its target from the bound accelerator)
    }
  }
  return GlStatus::Ok;
}

GlStatus GlService::bind_kernel_client(uint64_t pid, uint32_t handle) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  Context* c = p->find(handle);
  if (!c || !c->api) [[unlikely]] return GlStatus::InvalidHandle;
  if (webgl::IAccelerator* acc = webgl::accelerator()) {
    if (webgl::IAccelerator* bound = acc->bind_kernel_client(pid)) {
      c->transport_accelerator = bound;
      c->api->set_accelerator(bound);
      c->api->surface_changed();
    }
  }
  return GlStatus::Ok;
}

GlStatus GlService::delete_context(uint64_t pid, uint32_t handle) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  for (uint64_t i = 0; i < p->contexts.count(); ++i) {
    if (p->contexts[i] && p->contexts[i]->handle == handle) {
      report(pid, *p->contexts[i]);
      p->contexts.remove_at(i);      // (the API goes before its share group: members in that order)
      return GlStatus::Ok;
    }
  }
  return GlStatus::InvalidHandle;
}

GlStatus GlService::share_objects(uint64_t pid, uint32_t source, uint32_t context) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  Context* from = p->find(source);
  Context* to = p->find(context);
  if (!from || !to) [[unlikely]] return GlStatus::InvalidHandle;
  if (from->group.get() == to->group.get()) return GlStatus::Ok;
  // The target keeps its state (it may even be current) and takes the source's objects.
  to->api->join_group(*from->group);
  to->group = from->group;
  return GlStatus::Ok;
}

GlStatus GlService::copy_context(uint64_t pid, uint32_t source, uint32_t target, uint32_t mask) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  Context* from = p->find(source);
  Context* to = p->find(target);
  if (!from || !to) [[unlikely]] return GlStatus::InvalidHandle;
  if (to->thread) [[unlikely]] return GlStatus::Busy;      // (the destination must not be current on any thread, as Windows requires)
  if (mask && from != to) to->api->copy_state_from(*from->api, mask);
  return GlStatus::Ok;
}

GlService::Surface* GlService::surface_for(Process& p, const SurfaceRequest& r) {
  Surface* s = p.surface(r.window);
  if (s) {
    if (s->surface->width() != r.width || s->surface->height() != r.height) s->surface->resize(r.width, r.height);
    return s;
  }
  UniquePointer<Surface> made = UniquePointer<Surface>::make(a_);
  if (!made) [[unlikely]] return nullptr;
  SurfaceConfig config;
  config.width = r.width ? r.width : 1;
  config.height = r.height ? r.height : 1;
  config.double_buffered = r.double_buffered;
  config.depth_bits = r.depth_bits;
  config.stencil_bits = r.stencil_bits;
  config.alpha_bits = r.alpha_bits;
  config.accum_bits = r.accum_bits;
  made->surface = UniquePointer<GlSurface>::make(a_, a_, config);
  if (!made->surface || !made->surface->valid()) return nullptr;
  made->window = r.window;
  Surface* result = made.get();
  if (!p.surfaces.push_back(static_cast<UniquePointer<Surface>&&>(made))) [[unlikely]] return nullptr;
  return result;
}

GlStatus GlService::make_current(uint64_t pid, uint64_t thread, uint32_t context, const SurfaceRequest& request) {
  SharedPointer<Process> p = process(pid, context != 0);
  if (!p) return context ? GlStatus::NoMemory : GlStatus::Ok;
  kernel::ScopedMutex g(p->lock);
  Context* old = p->current(thread);
  if (context == 0) {
    if (old) {
      old->thread = 0;
      old->api->bind_surface(nullptr);
    }
    return GlStatus::Ok;
  }
  Context* c = p->find(context);
  if (!c) [[unlikely]] return GlStatus::InvalidHandle;
  if (c->thread && c->thread != thread) return GlStatus::Busy;
  Surface* s = request.window ? surface_for(*p, request) : nullptr;
  if (request.window && !s) [[unlikely]] return GlStatus::NoMemory;
  if (old && old != c) {
    old->thread = 0;
    old->api->bind_surface(nullptr);
  }
  c->thread = thread;
  c->window = request.window;
  c->api->bind_surface(s ? s->surface.get() : nullptr);
  return GlStatus::Ok;
}

GlStatus GlService::execute_in(uint64_t pid, Process& p, Context& c, ConstByteView stream, IClientMemory& memory, uint64_t* result) {
  *result = 0;
  if (!c.api) return GlStatus::NoContext;
  *result = c.api->execute(stream, memory);
  // (a program whose frames are slow: its statistics every kReportDraws draws too, not only every kReportFrames frames)
  const webgl::GlContext::HardwareStats& stats = c.api->hardware_stats();
  if (stats.gpu_draws + stats.cpu_draws >= kReportDraws) {
    report(pid, c);
    c.api->reset_hardware_stats();
  }
  return GlStatus::Ok;
}

GlStatus GlService::execute(uint64_t pid, uint64_t thread, ConstByteView stream, IClientMemory& memory, uint64_t* result) {
  *result = 0;
  SharedPointer<Process> p = process(pid, false);
  if (!p) return GlStatus::NoContext;
  kernel::ScopedMutex g(p->lock);
  Context* c = p->current(thread);
  if (!c) return GlStatus::NoContext;
  return execute_in(pid, *p, *c, stream, memory, result);
}

GlStatus GlService::execute_handle(uint64_t pid, uint32_t context, ConstByteView stream, IClientMemory& memory, uint64_t* result) {
  *result = 0;
  SharedPointer<Process> p = process(pid, false);
  if (!p) return GlStatus::NoContext;
  kernel::ScopedMutex g(p->lock);
  Context* c = p->find(context);
  if (!c) return GlStatus::NoContext;
  return execute_in(pid, *p, *c, stream, memory, result);
}

void GlService::report(uint64_t pid, const Context& c) const {
  if (!report_ || !c.api) return;
  const webgl::GlContext::HardwareStats& stats = c.api->hardware_stats();
  if (stats.gpu_draws || stats.cpu_draws) report_(pid, stats, "");
}

// The pictures the 3D hardware drew for the contexts drawing to `surface` are brought into its images (before they are shown or swapped).
void GlService::sync_hardware(Process& p, GlSurface* surface) {
  for (const UniquePointer<Context>& c : p.contexts)
    if (c && c->api && c->api->surface() == surface) c->api->sync_hardware();
}

GlStatus GlService::swap(uint64_t pid, uint64_t window, uint32_t width, uint32_t height, bool do_swap, PresentFunction present, void* present_context,
                         bool* shown, bool window_pictures) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  ByteBuffer rows(a_);
  uint32_t w = 0, h = 0;
  // The front buffer's pixels for `present`: top row first (GL keeps the bottom row first).
  const auto front_rows = [&](GlSurface& surface) {
    const webgl::Image& front = surface.front();
    if (!present || !front.defined()) return true;
    const uint64_t row = uint64_t{front.w} * 4;
    rows.clear();
    if (!rows.put_zeros(row * front.h)) return false;
    ByteView dst = rows.writable_view();
    const ConstByteView src = front.px.view();
    for (uint32_t y = 0; y < front.h; ++y) dst.subview(uint64_t{y} * row, row).copy_from(src.subview(uint64_t{front.h - 1 - y} * row, row));
    w = front.w;
    h = front.h;
    return true;
  };
  // A changed window size takes effect from the next frame (the contexts drawing to it see the new images when they next run).
  const auto resized = [&](GlSurface& surface) {
    if (width && height && (width != surface.width() || height != surface.height())) surface.resize(width, height);
  };
  const webgl::WindowPicturePresent picture_present = window_pictures ? webgl::window_picture_present() : nullptr;
  bool presented = false;
  {
    kernel::ScopedMutex g(p->lock);
    Surface* s = p->surface(window);
    if (!s) [[unlikely]] return GlStatus::InvalidHandle;
    GlSurface* surface = s->surface.get();
    webgl::IAccelerator* acc = nullptr;
    for (const UniquePointer<Context>& c : p->contexts)
      if (c && c->api && c->api->surface() == surface) {
        acc = c->api->hardware_accelerator();
        if (acc) break;
      }
    const uint32_t hw_surface = acc ? surface->hw_handle(acc) : 0;
    webgl::AccelSurfaceBuffers buffers;
    const bool on_device = hw_surface && acc->surface_buffers(hw_surface, &buffers) && buffers.front && buffers.width == surface->width() && buffers.height == surface->height();
    // A long-running program's draw statistics are reported every kReportFrames frames (and the rest when its context goes), so a run that is stopped still says them.
    for (const UniquePointer<Context>& c : p->contexts) {
      if (!c || !c->api || c->api->surface() != surface || ++c->frames_since_report < kReportFrames) continue;
      c->frames_since_report = 0;
      report(pid, *c);
      c->api->reset_hardware_stats();
    }
    if (on_device) {
      if (do_swap) surface->swap(acc);
      // (the window system's picture: on the device; no read-back)
      if (picture_present) presented = acc->present_surface(surface->hw_handle(acc), window);
      if (!presented && picture_present) {
        // (a window that cannot show a picture - a bitmap, a non-desktop window: read the front allocation into the CPU image for SetDIBitsToDevice)
        webgl::Image& f = surface->front();
        if (f.defined() && f.px.size() == uint64_t{f.w} * f.h * 4 && acc->read_front(surface->hw_handle(acc), f.px.writable_view())) f.touched();
        if (!front_rows(*surface)) [[unlikely]] return GlStatus::NoMemory;
      }
      resized(*surface);
    } else {
      sync_hardware(*p, surface);
      if (do_swap) surface->swap(acc);
      if (!front_rows(*surface)) [[unlikely]] return GlStatus::NoMemory;
      resized(*surface);
    }
  }
  if (shown) *shown = presented;
  if (!presented && present && w) present(present_context, window, rows.view(), w, h);
  return GlStatus::Ok;
}

GlStatus GlService::surface_buffer(uint64_t pid, uint64_t window, bool back, uint32_t* allocation, uint32_t* sync, uint32_t* width, uint32_t* height,
                                   uint32_t* format) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  Surface* s = p->surface(window);
  if (!s) [[unlikely]] return GlStatus::InvalidHandle;
  for (const UniquePointer<Context>& c : p->contexts) {
    if (!c || !c->api || c->api->surface() != s->surface.get()) continue;
    webgl::IAccelerator* acc = c->api->hardware_accelerator();
    if (!acc) continue;
    const uint32_t target = s->surface->hw_handle(acc);
    webgl::AccelSurfaceBuffers buffers;
    if (!target || !acc->surface_buffers(target, &buffers)) continue;
    if (allocation) *allocation = back ? buffers.back : buffers.front;
    if (sync) *sync = buffers.fence;
    if (width) *width = buffers.width;
    if (height) *height = buffers.height;
    if (format) *format = buffers.format;
    return GlStatus::Ok;
  }
  return GlStatus::NoContext;
}

GlStatus GlService::destroy_surface(uint64_t pid, uint64_t window) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  for (uint64_t i = 0; i < p->surfaces.count(); ++i) {
    if (!p->surfaces[i] || p->surfaces[i]->window != window) continue;
    GlSurface* gone = p->surfaces[i]->surface.get();
    for (const UniquePointer<Context>& c : p->contexts) {
      if (!c || !c->api || c->api->surface() != gone) continue;
      c->api->bind_surface(nullptr);
      c->window = 0;
    }
    p->surfaces.remove_at(i);
    return GlStatus::Ok;
  }
  return GlStatus::InvalidHandle;
}

bool GlService::take_flushed(uint64_t pid, uint64_t window) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) return false;
  kernel::ScopedMutex g(p->lock);
  Surface* s = p->surface(window);
  return s && s->surface->take_flushed();
}

GlStatus GlService::read_front(uint64_t pid, uint64_t window, ByteView out, uint32_t pitch, uint32_t* width, uint32_t* height) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) [[unlikely]] return GlStatus::InvalidHandle;
  kernel::ScopedMutex g(p->lock);
  Surface* s = p->surface(window);
  if (!s) [[unlikely]] return GlStatus::InvalidHandle;
  GlSurface* surface = s->surface.get();
  webgl::IAccelerator* acc = nullptr;
  for (const UniquePointer<Context>& c : p->contexts)
    if (c && c->api && c->api->surface() == surface) {
      acc = c->api->hardware_accelerator();
      if (acc) break;
    }
  const uint32_t hw_surface = acc ? surface->hw_handle(acc) : 0;
  webgl::AccelSurfaceBuffers buffers;
  const bool on_device = hw_surface && acc->surface_buffers(hw_surface, &buffers) && buffers.front && buffers.width == surface->width() && buffers.height == surface->height();
  webgl::Image& front = surface->front();
  if (on_device) {
    if (front.defined() && front.px.size() == uint64_t{front.w} * front.h * 4 && acc->read_front(hw_surface, front.px.writable_view())) front.touched();
  } else {
    sync_hardware(*p, surface);
  }
  *width = front.w;
  *height = front.h;
  if (out.empty()) return GlStatus::Ok;
  if (pitch < uint64_t{front.w} * 4 || out.size() / pitch < front.h) [[unlikely]] return GlStatus::InvalidParameter;
  const ConstByteView px = front.px.view();
  for (uint32_t y = 0; y < front.h; ++y) {
    // GL keeps the bottom row first.
    const ConstByteView src = px.subview(uint64_t{front.h - 1 - y} * front.w * 4, uint64_t{front.w} * 4);
    ByteView dst = out.subview(uint64_t{y} * pitch, uint64_t{front.w} * 4);
    for (uint64_t x = 0; x < front.w; ++x) {
      dst[x * 4] = src[x * 4 + 2];
      dst[x * 4 + 1] = src[x * 4 + 1];
      dst[x * 4 + 2] = src[x * 4];
      dst[x * 4 + 3] = src[x * 4 + 3];
    }
  }
  return GlStatus::Ok;
}

void GlService::process_exited(uint64_t pid) {
  SharedPointer<Process> gone;
  {
    kernel::ScopedMutex g(lock_);
    gone = processes_.find(process_hash(pid), [pid](const network::SocketKey&, const Process& process) { return process.pid == pid; });
    if (gone) processes_.remove(process_hash(pid), gone.get());
  }
  if (!gone) return;
  kernel::ScopedMutex g(gone->lock);      // (a thread still inside a call finishes first)
  for (const UniquePointer<Context>& c : gone->contexts)
    if (c) report(pid, *c);
  gone->contexts.clear();
  gone->surfaces.clear();
  // (the transport's dxgk devices and contexts of the process are closed through the accelerator: queued work's references keep its allocations alive until it has run)
  if (webgl::IAccelerator* acc = webgl::accelerator()) acc->release_process(pid);
}

bool GlService::hardware_stats(uint64_t pid, uint32_t context, webgl::GlContext::HardwareStats* out, const char** accelerator) {
  if (accelerator) {
    const webgl::IAccelerator* acc = webgl::accelerator();
    *accelerator = acc ? acc->name() : nullptr;
  }
  SharedPointer<Process> p = process(pid, false);
  if (!p) return false;
  kernel::ScopedMutex g(p->lock);
  Context* c = p->find(context);
  if (!c || !c->api) return false;
  *out = c->api->hardware_stats();
  return true;
}

uint32_t GlService::context_count(uint64_t pid) {
  SharedPointer<Process> p = process(pid, false);
  if (!p) return 0;
  kernel::ScopedMutex g(p->lock);
  return static_cast<uint32_t>(p->contexts.count());
}

}  // namespace opengl
