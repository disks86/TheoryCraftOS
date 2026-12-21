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

// The OpenGL transport over the Direct3D layer: the hooks win32k/Dxg calls for an OpenGL context (client hint OpenGL: create, destroy, escape, present)
// and the submitter dxgkrnl's worker calls for a queued GL stream (D3DKMTSubmitCommand). Synchronous GL operations are the GL escapes of GlTransport.h;
// each runs the queued GL submissions first (the kernel's queues are pumped), then the operation in the service under the process's lock. Queued streams
// run in GlService::execute_handle on dxg-worker, reading only their kept values (KeptMemory).
#include "OpenGl/WindowsGl.hpp"
#include "Kernel/Dxgkrnl/DxgKernel.hpp"
#include "OpenGl/GlService.hpp"
#include "OpenGl/GlStream.hpp"
#include "OpenGl/GlTransport.h"
#include "Process/DxgBufferFile.hpp"
#include "Process/GlPresent.hpp"
#include "Process/LinuxFiles.hpp"
#include "Process/ProcessFiles.hpp"
#include "Process/Syscall.hpp"
#include "Process/Win32k/Dxg/DxgInternal.hpp"
#include "Process/Win32k/Win32k.hpp"
#include "Process/WindowsMemory.hpp"

namespace opengl {

namespace {

namespace status = dxgk::status;
constexpr uint32_t kAccessViolation = 0xC0000005u, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du, kNoMemory = 0xC0000017u, kNotSupported = 0xC00000BBu,
                   kInvalidDeviceState = 0xC0000184u, kResourceInUse = 0xC0000708u;

uint32_t le32_at(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
uint64_t le64_at(const uint8_t* p) { return uint64_t{le32_at(p)} | uint64_t{le32_at(p + 4)} << 32; }

uint32_t to_nt(GlStatus s) {
  switch (s) {
    case GlStatus::Ok: return 0;
    case GlStatus::InvalidHandle: return kInvalidHandle;
    case GlStatus::InvalidParameter: return kInvalidParameter;
    case GlStatus::NoMemory: return kNoMemory;
    case GlStatus::NoContext: return kInvalidDeviceState;
    case GlStatus::Busy: return kResourceInUse;
  }
  return kInvalidParameter;
}

// The program's memory as a synchronous escape's stream reaches it.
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

uint64_t thread_of(process::Process& p) {
  process::IProcessRuntime* rt = p.runtime();
  return rt ? rt->current_thread_id() : 1;
}

bool linux_process_of(process::Process& p) { return p.abi() != process::SyscallAbi::Windows; }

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

// Maps a dxgk context handle of the process to the OpenGL service's context (0 if it is not an OpenGL context).
bool gl_token_of(process::win32k::dxg::Session& s, dxgk::Handle context, uint32_t* token) {
  kernel::ScopedMutex g(s.state().lock);
  process::win32k::dxg::ContextRecord* rec = s.state().find_context(context);
  if (!rec || !rec->gl) return false;
  *token = rec->gl_token;
  return true;
}

// FRONT_TO_BUFFER: the window's front image into the GPU image of dmabuf `fd`, in the image's channel order and rows (8-bit, four channels).
uint32_t front_to_buffer(GlService& service, process::Process& p, process::win32k::Call& call, uint64_t data, uint64_t window, uint64_t fd) {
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
  if (!call.write_u32(data + offsetof(TcosGlFrontToBuffer, width), w) || !call.write_u32(data + offsetof(TcosGlFrontToBuffer, height), h)) return kAccessViolation;
  if (w == 0 || h == 0) return 0;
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
  return object->gpu_buffer->copy_image(pixels.writable_view(), true) ? 0 : kResourceInUse;
}

uint64_t g_streams_handed = 0, g_streams_full = 0, g_streams_waited = 0;

uint32_t gl_create_context(uint64_t pid, uint32_t major, uint32_t minor, uint32_t flags, uint32_t share_token, uint32_t* gl_token) {
  GlService* service = system_gl();
  if (!service) return kNotSupported;
  ContextRequest cr;
  cr.major = major;
  cr.minor = minor;
  cr.share = share_token;
  cr.core_profile = (flags & TCOS_GL_CREATE_CORE) != 0;
  cr.forward_compatible = (flags & TCOS_GL_CREATE_FORWARD) != 0;
  cr.debug = (flags & TCOS_GL_CREATE_DEBUG) != 0;
  cr.es = (flags & TCOS_GL_CREATE_ES) != 0;
  uint32_t handle = 0;
  const GlStatus s = service->create_context(pid, cr, &handle);
  if (s != GlStatus::Ok) return to_nt(s);
  *gl_token = handle;
  return 0;
}

void gl_bind_context(uint64_t pid, dxgk::Handle device, dxgk::Handle context, uint32_t gl_token) {
  GlService* service = system_gl();
  if (service) service->bind_context(pid, gl_token, device, context);
}

uint32_t gl_destroy_context(uint64_t pid, uint32_t gl_token) {
  GlService* service = system_gl();
  if (!service) return kNotSupported;
  const GlStatus s = service->delete_context(pid, gl_token);
  return s == GlStatus::Ok || s == GlStatus::InvalidHandle ? 0 : to_nt(s);
}

uint32_t gl_present(process::win32k::dxg::Session& s, process::win32k::Call& call, dxgk::Handle, uint32_t gl_token, uint64_t window, uint32_t width, uint32_t height,
                    uint32_t* result) {
  GlService* service = system_gl();
  if (!service) return kNotSupported;
  process::Process& p = call.process();
  const bool linux_process = linux_process_of(p);
  // (the streams queued before the swap run first: the surface holds their frames)
  s.kernel().pump();
  PresentState st;
  st.pid = s.pid();
  const GlStatus gs = service->swap(s.pid(), window, width, height, true, linux_process ? nullptr : &present_to_window, &st,
                                    linux_process ? nullptr : &present_picture_to_window);
  if (gs != GlStatus::Ok) return to_nt(gs);
  *result = st.shown ? 1 : 0;
  (void)gl_token;
  return 0;
}

uint32_t gl_escape(process::win32k::dxg::Session& s, process::win32k::Call& call, uint64_t data, uint32_t size, ConstByteView request) {
  GlService* service = system_gl();
  if (!service) return kNotSupported;
  process::Process& p = call.process();
  const bool linux_process = linux_process_of(p);
  const uint64_t pid = s.pid();
  const uint8_t* q = request.data();
  if (size < 4) return kInvalidParameter;
  const uint32_t op = le32_at(q);
  // Every synchronous operation comes after the streams already queued on the program's contexts.
  s.kernel().pump();
  switch (op) {
    case TCOS_GL_OP_EXECUTE: {
      if (size < offsetof(TcosGlExecute, words)) return kInvalidParameter;
      const uint32_t context = le32_at(q + offsetof(TcosGlExecute, context));
      const uint32_t length = le32_at(q + offsetof(TcosGlExecute, length));
      if (context == 0 || length > dxgk::kMaxGlStreamBytes || (length & 3) || size < offsetof(TcosGlExecute, words) + length) return kInvalidParameter;
      uint32_t token = 0;
      if (!gl_token_of(s, context, &token)) return kInvalidHandle;
      ProcessMemory memory(p, linux_process);
      uint64_t result = 0;
      __atomic_add_fetch(&g_streams_waited, 1, __ATOMIC_RELAXED);
      const GlStatus gs = service->execute_handle(pid, token, ConstByteView(q + offsetof(TcosGlExecute, words), length), memory, &result);
      if (gs != GlStatus::Ok) return to_nt(gs);
      return call.write_u64(data + offsetof(TcosGlExecute, result), result) ? 0 : kAccessViolation;
    }
    case TCOS_GL_OP_MAKE_CURRENT: {
      if (size < sizeof(TcosGlMakeCurrent)) return kInvalidParameter;
      const uint32_t context = le32_at(q + offsetof(TcosGlMakeCurrent, context));
      uint32_t token = 0;
      if (context != 0) {
        if (!gl_token_of(s, context, &token)) return kInvalidHandle;
      }
      const uint64_t window = le64_at(q + offsetof(TcosGlMakeCurrent, window));
      const uint32_t width = le32_at(q + offsetof(TcosGlMakeCurrent, width)), height = le32_at(q + offsetof(TcosGlMakeCurrent, height));
      const uint32_t flags = le32_at(q + offsetof(TcosGlMakeCurrent, flags));
      SurfaceRequest sr;
      sr.window = window;
      sr.width = width ? width : 1;
      sr.height = height ? height : 1;
      if (sr.width > 16384 || sr.height > 16384) return kInvalidParameter;
      sr.double_buffered = (flags & 1) != 0;
      sr.depth_bits = (flags & 2) ? 24 : 0;
      sr.stencil_bits = (flags & 4) ? 8 : 0;
      sr.accum_bits = (flags & 8) ? 64 : 0;
      sr.alpha_bits = (flags & 16) ? 8 : 0;
      return to_nt(service->make_current(pid, thread_of(p), token, sr));
    }
    case TCOS_GL_OP_SHARE_LISTS: {
      if (size < sizeof(TcosGlShareLists)) return kInvalidParameter;
      const uint32_t source = le32_at(q + offsetof(TcosGlShareLists, source)), target = le32_at(q + offsetof(TcosGlShareLists, target));
      uint32_t source_token = 0, target_token = 0;
      if (!gl_token_of(s, source, &source_token) || !gl_token_of(s, target, &target_token)) return kInvalidHandle;
      return to_nt(service->share_objects(pid, source_token, target_token));
    }
    case TCOS_GL_OP_READ_FRONT: {
      if (size < sizeof(TcosGlReadFront)) return kInvalidParameter;
      const uint64_t window = le64_at(q + offsetof(TcosGlReadFront, window));
      const uint64_t pixels = le64_at(q + offsetof(TcosGlReadFront, data));
      const uint32_t length = le32_at(q + offsetof(TcosGlReadFront, length));
      uint32_t w = 0, h = 0;
      GlStatus gs = service->read_front(pid, window, ByteView(), 0, &w, &h);
      if (gs != GlStatus::Ok) return to_nt(gs);
      if (!call.write_u32(data + offsetof(TcosGlReadFront, width), w) || !call.write_u32(data + offsetof(TcosGlReadFront, height), h)) return kAccessViolation;
      if (pixels == 0) return 0;
      const uint64_t bytes = uint64_t{w} * h * 4;
      if (length < bytes) return kInvalidParameter;
      ByteBuffer front(service->allocator());
      if (!front.put_zeros(bytes)) return kNoMemory;
      gs = service->read_front(pid, window, front.writable_view(), w * 4, &w, &h);
      if (gs != GlStatus::Ok) return to_nt(gs);
      return p.write_user(pixels, front.view()) ? 0 : kAccessViolation;
    }
    case TCOS_GL_OP_FLUSHED: {
      if (size < sizeof(TcosGlFlushed)) return kInvalidParameter;
      const uint64_t window = le64_at(q + offsetof(TcosGlFlushed, window));
      const uint32_t width = le32_at(q + offsetof(TcosGlFlushed, width)), height = le32_at(q + offsetof(TcosGlFlushed, height));
      if (width > 16384 || height > 16384) return kInvalidParameter;
      if (!service->take_flushed(pid, window)) return call.write_u32(data + offsetof(TcosGlFlushed, result), 2) ? 0 : kAccessViolation;
      PresentState st;
      st.pid = pid;
      const GlStatus gs = service->swap(pid, window, width, height, false, linux_process ? nullptr : &present_to_window, &st,
                                        linux_process ? nullptr : &present_picture_to_window);
      if (gs != GlStatus::Ok) return to_nt(gs);
      return call.write_u32(data + offsetof(TcosGlFlushed, result), st.shown ? 1 : 0) ? 0 : kAccessViolation;
    }
    case TCOS_GL_OP_DESTROY_SURFACE: {
      if (size < sizeof(TcosGlDestroySurface)) return kInvalidParameter;
      const uint64_t window = le64_at(q + offsetof(TcosGlDestroySurface, window));
      return to_nt(service->destroy_surface(pid, window));
    }
    case TCOS_GL_OP_FRONT_TO_BUFFER: {
      if (size < sizeof(TcosGlFrontToBuffer)) return kInvalidParameter;
      if (!linux_process) return kNotSupported;
      const uint64_t window = le64_at(q + offsetof(TcosGlFrontToBuffer, window));
      const int32_t fd = static_cast<int32_t>(le32_at(q + offsetof(TcosGlFrontToBuffer, fd)));
      if (fd < 0) return kInvalidHandle;
      return front_to_buffer(*service, p, call, data, window, static_cast<uint64_t>(fd));
    }
    default: return kInvalidParameter;
  }
}

class GlSubmitter final : public dxgk::IGlSubmitter {
 public:
  dxgk::NtStatus execute(dxgk::ProcessId pid, uint32_t gl_token, ConstByteView words, uint64_t kept_base, ConstByteView kept, uint64_t* result) override {
    GlService* service = system_gl();
    if (!service) return status::kNotSupported;
    KeptMemory memory(kept_base, kept);
    const GlStatus s = service->execute_handle(pid, gl_token, words, memory, result);
    __atomic_add_fetch(&g_streams_handed, 1, __ATOMIC_RELAXED);
    // (a stream whose context is gone meanwhile runs nothing, as the old worker did)
    if (s == GlStatus::Ok || s == GlStatus::NoContext) return status::kSuccess;
    return to_nt(s);
  }
};

void gl_submit_refused() { __atomic_add_fetch(&g_streams_full, 1, __ATOMIC_RELAXED); }

GlSubmitter g_submitter;
const process::win32k::dxg::GlDxgHooks g_hooks = {&gl_create_context, &gl_bind_context, &gl_destroy_context, &gl_escape, &gl_present, &gl_submit_refused};

}  // namespace

void install_gl_dxg(GlService& service) {
  set_system_gl(&service);
  dxgk::set_gl_submitter(&g_submitter);
  process::win32k::dxg::set_gl_hooks(&g_hooks);
  process::win32k::register_process_exit_hook([](uint64_t pid) { gl_process_exited(pid); });
}

GlWorkCounts gl_work_counts() {
  GlWorkCounts c;
  c.handed_over = __atomic_load_n(&g_streams_handed, __ATOMIC_RELAXED);
  c.queue_full = __atomic_load_n(&g_streams_full, __ATOMIC_RELAXED);
  c.waited_for = __atomic_load_n(&g_streams_waited, __ATOMIC_RELAXED);
  return c;
}

void gl_process_exited(uint64_t pid) {
  if (GlService* service = system_gl()) service->process_exited(pid);
}

}  // namespace opengl
