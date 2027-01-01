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

// Maps a dxgk context handle of the process to the OpenGL service's context (0 if it is not an OpenGL context).
bool gl_token_of(process::win32k::dxg::Session& s, dxgk::Handle context, uint32_t* token) {
  kernel::ScopedMutex g(s.state().lock);
  process::win32k::dxg::ContextRecord* rec = s.state().find_context(context);
  if (!rec || !rec->gl) return false;
  *token = rec->gl_token;
  return true;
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
  bool shown = false;
  const GlStatus gs = service->swap(s.pid(), window, width, height, true, nullptr, nullptr, &shown, !linux_process);
  if (gs != GlStatus::Ok) return to_nt(gs);
  *result = shown ? 1 : 0;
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
      bool shown = false;
      const GlStatus gs = service->swap(pid, window, width, height, false, nullptr, nullptr, &shown, !linux_process);
      if (gs != GlStatus::Ok) return to_nt(gs);
      return call.write_u32(data + offsetof(TcosGlFlushed, result), shown ? 1 : 0) ? 0 : kAccessViolation;
    }
    case TCOS_GL_OP_DESTROY_SURFACE: {
      if (size < sizeof(TcosGlDestroySurface)) return kInvalidParameter;
      const uint64_t window = le64_at(q + offsetof(TcosGlDestroySurface, window));
      return to_nt(service->destroy_surface(pid, window));
    }
    case TCOS_GL_OP_SURFACE_BUFFER: {
      if (size < sizeof(TcosGlSurfaceBuffer)) return kInvalidParameter;
      const uint64_t window = le64_at(q + offsetof(TcosGlSurfaceBuffer, window));
      const bool back = le32_at(q + offsetof(TcosGlSurfaceBuffer, back)) != 0;
      uint32_t allocation = 0, sync = 0, width = 0, height = 0, format = 0;
      const GlStatus gs = service->surface_buffer(pid, window, back, &allocation, &sync, &width, &height, &format);
      if (gs != GlStatus::Ok) return to_nt(gs);
      if (!call.write_u32(data + offsetof(TcosGlSurfaceBuffer, allocation), allocation) ||
          !call.write_u32(data + offsetof(TcosGlSurfaceBuffer, sync), sync) || !call.write_u32(data + offsetof(TcosGlSurfaceBuffer, width), width) ||
          !call.write_u32(data + offsetof(TcosGlSurfaceBuffer, height), height) || !call.write_u32(data + offsetof(TcosGlSurfaceBuffer, format), format))
        return kAccessViolation;
      return 0;
    }
    case TCOS_GL_OP_COPY_CONTEXT: {
      if (size < sizeof(TcosGlCopyContext)) return kInvalidParameter;
      const uint32_t source = le32_at(q + offsetof(TcosGlCopyContext, source));
      const uint32_t target = le32_at(q + offsetof(TcosGlCopyContext, target));
      const uint32_t mask = le32_at(q + offsetof(TcosGlCopyContext, mask));
      uint32_t source_token = 0, target_token = 0;
      if (!gl_token_of(s, source, &source_token) || !gl_token_of(s, target, &target_token)) return kInvalidHandle;
      return to_nt(service->copy_context(pid, source_token, target_token, mask));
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
