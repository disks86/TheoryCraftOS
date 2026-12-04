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

// The front ends of the kernel's OpenGL over GlService: NtTcosOpenGl for Windows programs and /dev/dxg's TCOS_DXG_IOCTL_GL for Linux programs, one request layout
// (src/Process/WindowsOpenGl.hpp) for both. They differ in where the memory handed to the program comes from and in that a Linux window is never shown by the kernel.
#include "OpenGl/WindowsGl.hpp"
#include "OpenGl/GlAsync.hpp"
#include "OpenGl/GlService.hpp"
#include "Kernel/Thread.hpp"
#include "Process/DxgBufferFile.hpp"
#include "Process/LinuxFiles.hpp"
#include "Process/ProcessFiles.hpp"
#include "Process/WindowsMemory.hpp"
#include "Process/WindowsOpenGl.hpp"

namespace opengl {

namespace {

constexpr uint32_t kSuccess = 0, kAccessViolation = 0xC0000005u, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du, kNoMemory = 0xC0000017u, kNotSupported = 0xC00000BBu,
                   kInvalidDeviceState = 0xC0000184u, kResourceInUse = 0xC0000708u;
constexpr uint32_t kRequestSize = 64;
constexpr uint32_t kMaxKeptBytes = 1048576;      // GL_KEPT_BYTES (GlClient.h)
enum : uint32_t { kCreate = 1, kDelete, kMakeCurrent, kExecute, kSwap, kReadFront, kShareLists, kFlushed, kDestroySurface, kFrontToBuffer };

uint32_t le32(ConstByteView b, uint32_t at) { return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24; }
uint64_t le64(ConstByteView b, uint32_t at) { return uint64_t(le32(b, at)) | uint64_t(le32(b, at + 4)) << 32; }

uint32_t to_nt(GlStatus s) {
  switch (s) {
    case GlStatus::Ok: return kSuccess;
    case GlStatus::InvalidHandle: return kInvalidHandle;
    case GlStatus::InvalidParameter: return kInvalidParameter;
    case GlStatus::NoMemory: return kNoMemory;
    case GlStatus::NoContext: return kInvalidDeviceState;
    case GlStatus::Busy: return kResourceInUse;
  }
  return kInvalidParameter;
}

// The program's memory as the GL reaches it.
class ProcessMemory final : public IClientMemory {
 public:
  ProcessMemory(process::Process& p, bool linux_process) : p_(p), linux_(linux_process) {}
  bool read(uint64_t address, ByteView out) override { return p_.read_user(address, out); }
  bool write(uint64_t address, ConstByteView data) override { return p_.write_user(address, data); }
  uint64_t allocate(uint64_t bytes) override {
    return linux_ ? process::linuxabi::map_user_memory(p_, bytes) : process::windowsabi::allocate_user_memory(p_, bytes);
  }
  void release(uint64_t address, uint64_t bytes) override {
    if (linux_) process::linuxabi::unmap_user_memory(p_, address, bytes);
    else process::windowsabi::free_user_memory(p_, address);
  }

 private:
  process::Process& p_;
  bool linux_;
};

struct PresentState {
  uint64_t pid = 0;
  bool shown = false;
};

bool present_picture_to_window(void* context, uint64_t window, const SharedPointer<graphics::ShownPicture>& picture) {
  PresentState& st = *static_cast<PresentState*>(context);
  process::windowsabi::GlWindowPresentPicture present = process::windowsabi::gl_window_present_picture();
  st.shown = present && present(st.pid, window, picture);
  return st.shown;
}

void present_to_window(void* context, uint64_t window, ConstByteView rgba, uint32_t width, uint32_t height) {
  PresentState& st = *static_cast<PresentState*>(context);
  process::windowsabi::GlWindowPresent present = process::windowsabi::gl_window_present();
  st.shown = present && present(window, rgba, width, height);
}

// FRONT_TO_BUFFER: the window's front image into the GPU image of dmabuf `fd`, in the image's channel order and rows (8-bit, four channels).
uint32_t front_to_buffer(GlService& service, process::Process& p, uint64_t at, uint64_t window, uint64_t fd) {
  if (fd > 0x7FFFFFFFu || p.descriptor(fd) != process::DescriptorKind::File) return kInvalidHandle;
  const SharedPointer<process::OpenObject> object = p.files().shared_object(fd);      // (held: another thread may close the descriptor meanwhile)
  if (!object || !object->gpu_buffer) return kInvalidHandle;
  process::DxgBufferImage image;
  if (!object->gpu_buffer->describe(&image)) return kNotSupported;
  const bool bgra = image.format == 1 || image.format == 2 || image.format == 9;      // (dxgk::Format A8R8G8B8, X8R8G8B8, A8R8G8B8Srgb: B, G, R, A bytes as the front)
  const bool rgba = image.format == 3 || image.format == 4 || image.format == 10;     // (A8B8G8R8, X8B8G8R8, A8B8G8R8Srgb)
  if ((!bgra && !rgba) || image.width == 0 || image.height == 0 || image.pitch / 4 < image.width) return kInvalidHandle;
  uint32_t w = 0, h = 0;
  GlStatus s = service.read_front(p.id(), window, ByteView(), 0, &w, &h);
  if (s != GlStatus::Ok) return to_nt(s);
  uint8_t wh[8];
  for (int i = 0; i < 4; ++i) { wh[i] = uint8_t(w >> (8 * i)); wh[4 + i] = uint8_t(h >> (8 * i)); }
  if (!p.write_user(at + 36, ConstByteView(wh, 8))) return kAccessViolation;
  if (w == 0 || h == 0) return kSuccess;
  ByteBuffer front(service.allocator());
  if (!front.put_zeros(uint64_t{w} * h * 4)) return kNoMemory;
  s = service.read_front(p.id(), window, front.writable_view(), w * 4, &w, &h);
  if (s != GlStatus::Ok) return to_nt(s);
  // the image's own rows: the front's pixels where both have them, its old pixels elsewhere (read first, so a smaller front leaves them as they were)
  const uint32_t rows = h < image.height ? h : image.height, columns = w < image.width ? w : image.width;
  ByteBuffer pixels(service.allocator());
  if (!pixels.put_zeros(uint64_t{image.pitch} * image.height)) return kNoMemory;
  if ((columns < image.width || rows < image.height) && !object->gpu_buffer->copy_image(pixels.writable_view(), false)) return kResourceInUse;
  ByteView out = pixels.writable_view();
  const ConstByteView in = front.view();
  for (uint32_t y = 0; y < rows; ++y) {
    ByteView row = out.subview(uint64_t{y} * image.pitch, uint64_t{columns} * 4);
    row.copy_from(in.subview(uint64_t{y} * w * 4, uint64_t{columns} * 4));
    if (rgba)
      for (uint32_t x = 0; x < columns; ++x) {      // (B, G, R, A -> R, G, B, A)
        const uint8_t b = row[x * 4];
        row[x * 4] = row[x * 4 + 2];
        row[x * 4 + 2] = b;
      }
  }
  return object->gpu_buffer->copy_image(pixels.writable_view(), true) ? kSuccess : kResourceInUse;
}

uint64_t thread_of(process::Process& p) {
  process::IProcessRuntime* rt = p.runtime();
  return rt ? rt->current_thread_id() : 1;
}

// The worker: the streams programs hand over without waiting (GlAsync.hpp) run on a thread of its own, so a program's thread works out its next commands
// while the last ones are drawn. One thread for every program: each stream runs under its process's lock in the service, as a program's own calls do.
struct GlWorker {
  GlWorker(allocators::IAllocator& a, GlService& s) : queue(a), service(s) {}
  GlStreamQueue queue;
  GlService& service;
  kernel::Event queued{true};      // (auto-reset) a stream waits
  kernel::Event ran{true};         // (auto-reset) a stream has run: whoever waits for a process's streams looks again
  kernel::Thread* thread = nullptr;

  static void main(void* self) {
    GlWorker& w = *static_cast<GlWorker*>(self);
    for (;;) {
      w.queued.wait();
      for (UniquePointer<GlQueuedStream> s = w.queue.take(); s; s = w.queue.take()) {
        KeptMemory memory(s->kept_base, s->kept.view());
        uint64_t result = 0;
        // (a stream whose context is gone meanwhile runs nothing: the status is nobody's to see)
        (void)w.service.execute(s->pid, s->thread, s->words.view(), memory, &result);
        s.reset();
        w.queue.done();
        w.ran.set();
      }
    }
  }
  // Until none of the process's streams waits or runs: what the process asks next comes after them.
  void wait_idle(uint64_t pid) {
    for (uint32_t round = 0; queue.busy(pid); ++round) {
      if (round < 16) kernel::yield();
      else (void)ran.wait(200);      // (a timeout: `ran` wakes one waiter, and there may be several)
    }
  }
};
// Made once, by the first program that hands a stream over while the scheduler runs; never unmade. `g_worker_made` is what the requests read.
// What ran where, for the kernel's log (gl_work_counts).
uint64_t g_streams_handed = 0, g_streams_full = 0, g_streams_waited = 0;
UniquePointer<GlWorker> g_worker;
GlWorker* g_worker_made = nullptr;
kernel::Mutex g_worker_lock;
GlWorker* worker_now() { return __atomic_load_n(&g_worker_made, __ATOMIC_ACQUIRE); }
// (without a scheduler - the early boot - or without the thread, every stream runs in its program's call, as before)
GlWorker* worker_for(GlService& service) {
  if (GlWorker* made = worker_now()) return made;
  if (!kernel::running()) return nullptr;
  kernel::ScopedMutex guard(g_worker_lock);
  if (g_worker) return g_worker.get();
  g_worker = UniquePointer<GlWorker>::make(service.allocator(), service.allocator(), service);
  if (!g_worker) [[unlikely]] return nullptr;
  g_worker->thread = kernel::spawn(&GlWorker::main, g_worker.get(), "gl-worker");
  if (!g_worker->thread) [[unlikely]] {
    g_worker.reset();
    return nullptr;
  }
  __atomic_store_n(&g_worker_made, g_worker.get(), __ATOMIC_RELEASE);
  return g_worker.get();
}

}  // namespace

uint32_t gl_request(process::Process& p, uint64_t at, bool linux_process) {
  GlService* service = system_gl();
  if (!service) return kNotSupported;
  uint8_t storage[kRequestSize];
  if (!p.read_user(at, ByteView(storage, kRequestSize))) return kAccessViolation;
  const ConstByteView q(storage, kRequestSize);
  if (le32(q, 0) != kRequestSize) return kInvalidParameter;
  const uint32_t context = le32(q, 8), share = le32(q, 12), length = le32(q, 32), width = le32(q, 36), height = le32(q, 40), flags = le32(q, 44);
  const uint64_t window = le64(q, 16), data = le64(q, 24);
  const uint64_t pid = p.id();
  // A stream nothing waits for (kExecute with flag 1, from a library that queues: opengl32.dll) goes to the worker, with the values the library kept for it
  // (`window`: where they are in the program, `width`: how many bytes). Everything else comes after the streams the process has handed over.
  const bool hands_over = le32(q, 4) == kExecute && (flags & 1);
  GlWorker* worker = hands_over ? worker_for(*service) : worker_now();
  if (worker && hands_over && length <= kMaxStreamBytes && !(length & 3) && width <= kMaxKeptBytes) {
    UniquePointer<GlQueuedStream> queued = UniquePointer<GlQueuedStream>::make(service->allocator(), service->allocator());
    if (queued && queued->words.append_unwritten(length) && queued->kept.append_unwritten(width)) {
      if (!p.read_user(data, queued->words.writable_view()) || (width && !p.read_user(window, queued->kept.writable_view()))) [[unlikely]] return kAccessViolation;
      queued->pid = pid;
      queued->thread = thread_of(p);
      queued->kept_base = window;
      if (worker->queue.push(queued)) {
        worker->queued.set();
        __atomic_add_fetch(&g_streams_handed, 1, __ATOMIC_RELAXED);
        return kSuccess;
      }
      __atomic_add_fetch(&g_streams_full, 1, __ATOMIC_RELAXED);
      // (the queue is full: the stream runs here, after the ones that wait - which is what holds a program back that fills streams faster than they run)
    }
  }
  if (worker) worker->wait_idle(pid);
  const auto put_result = [&](uint64_t value) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = uint8_t(value >> (8 * i));
    return p.write_user(at + 48, ConstByteView(b, 8));
  };
  switch (le32(q, 4)) {
    case kCreate: {
      ContextRequest cr;
      cr.major = le32(q, 56);
      cr.minor = le32(q, 60);
      cr.share = share;
      cr.core_profile = flags & 1;
      cr.forward_compatible = flags & 2;
      cr.debug = flags & 4;
      cr.es = flags & 8;
      uint32_t handle = 0;
      const GlStatus s = service->create_context(pid, cr, &handle);
      if (s != GlStatus::Ok) return to_nt(s);
      return put_result(handle) ? kSuccess : kAccessViolation;
    }
    case kDelete: return to_nt(service->delete_context(pid, context));
    case kShareLists: return to_nt(service->share_objects(pid, share, context));
    case kMakeCurrent: {
      SurfaceRequest sr;
      sr.window = window;
      sr.width = width ? width : 1;
      sr.height = height ? height : 1;
      if (sr.width > 16384 || sr.height > 16384) return kInvalidParameter;
      sr.double_buffered = flags & 1;
      sr.depth_bits = flags & 2 ? 24 : 0;
      sr.stencil_bits = flags & 4 ? 8 : 0;
      sr.accum_bits = flags & 8 ? 64 : 0;
      sr.alpha_bits = flags & 16 ? 8 : 0;
      return to_nt(service->make_current(pid, thread_of(p), context, sr));
    }
    case kExecute: {
      if (length > kMaxStreamBytes || (length & 3)) return kInvalidParameter;
      ByteBuffer stream(service->allocator());
      if (!stream.put_zeros(length)) return kNoMemory;
      if (!p.read_user(data, stream.writable_view())) return kAccessViolation;
      ProcessMemory memory(p, linux_process);
      uint64_t result = 0;
      __atomic_add_fetch(&g_streams_waited, 1, __ATOMIC_RELAXED);
      const GlStatus s = service->execute(pid, thread_of(p), stream.view(), memory, &result);
      if (s != GlStatus::Ok) return to_nt(s);
      return put_result(result) ? kSuccess : kAccessViolation;
    }
    case kSwap: case kFlushed: {
      if (width > 16384 || height > 16384) return kInvalidParameter;
      PresentState st;
      st.pid = pid;
      if (le32(q, 4) == kFlushed && !service->take_flushed(pid, window)) return put_result(2) ? kSuccess : kAccessViolation;
      const GlStatus s = service->swap(pid, window, width, height, le32(q, 4) == kSwap, linux_process ? nullptr : &present_to_window, &st,
                                         linux_process ? nullptr : &present_picture_to_window);
      if (s != GlStatus::Ok) return to_nt(s);
      return put_result(st.shown ? 1 : 0) ? kSuccess : kAccessViolation;
    }
    case kReadFront: {
      uint32_t w = 0, h = 0;
      GlStatus s = service->read_front(pid, window, ByteView(), 0, &w, &h);
      if (s != GlStatus::Ok) return to_nt(s);
      uint8_t wh[8];
      for (int i = 0; i < 4; ++i) { wh[i] = uint8_t(w >> (8 * i)); wh[4 + i] = uint8_t(h >> (8 * i)); }
      if (!p.write_user(at + 36, ConstByteView(wh, 8))) return kAccessViolation;
      if (data == 0) return kSuccess;
      const uint64_t bytes = uint64_t{w} * h * 4;
      if (length < bytes) return kInvalidParameter;
      ByteBuffer pixels(service->allocator());
      if (!pixels.put_zeros(bytes)) return kNoMemory;
      s = service->read_front(pid, window, pixels.writable_view(), w * 4, &w, &h);
      if (s != GlStatus::Ok) return to_nt(s);
      return p.write_user(data, pixels.view()) ? kSuccess : kAccessViolation;
    }
    case kDestroySurface: return to_nt(service->destroy_surface(pid, window));
    case kFrontToBuffer: return linux_process ? front_to_buffer(*service, p, at, window, data) : kNotSupported;
    default: return kInvalidParameter;
  }
}

uint32_t windows_gl_service(process::Process& p, const process::SyscallRequest& r) { return gl_request(p, r.args[0], false); }

namespace {
uint32_t linux_gl_request(process::Process& p, uint64_t request) { return gl_request(p, request, true); }
}  // namespace

void install_windows_gl(GlService& service) {
  set_system_gl(&service);
  process::windowsabi::set_opengl_handler(&windows_gl_service);
}

GlWorkCounts gl_work_counts() {
  GlWorkCounts c;
  c.handed_over = __atomic_load_n(&g_streams_handed, __ATOMIC_RELAXED);
  c.queue_full = __atomic_load_n(&g_streams_full, __ATOMIC_RELAXED);
  c.waited_for = __atomic_load_n(&g_streams_waited, __ATOMIC_RELAXED);
  return c;
}

void gl_process_exited(uint64_t pid) {
  // (its streams that wait go unrun; one that runs is waited for - the service then drops the process's contexts)
  if (GlWorker* worker = worker_now()) {
    worker->queue.discard(pid);
    worker->wait_idle(pid);
  }
  if (GlService* service = system_gl()) service->process_exited(pid);
}

void install_linux_gl(GlService& service) {
  set_system_gl(&service);
  process::linuxabi::set_gl_request_handler(&linux_gl_request);
}

}  // namespace opengl

