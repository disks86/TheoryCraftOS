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
#include "Process/Win32k/Dxg/DxgInternal.hpp"
#include "Process/Win32k/Dxg/DxgLayouts.hpp"
#include "OpenGl/GlTransport.h"
#include "Process/WindowsProcess.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/Win32k/Win32kUser.hpp"
#include "Process/Win32k/Win32kUserMisc.hpp"

// Contexts and the work that goes to them: NtGdiDdDDICreateContext(Virtual), DestroyContext, Get/SetContextSchedulingPriority, Render, Present, Escape.
//
// A WDDM 1.x context hands the user-mode driver three buffers it fills before every Render call: the DMA buffer, the allocation list and the patch location list. Here the
// DMA buffer is the command stream of CommandStream.hpp and the allocation list names the allocations its indices refer to; the buffers are a region of the process's own
// memory that CreateContext maps (the kernel reads from there on Render, after copying: the process may change it meanwhile). The patch list is mapped for the driver's
// benefit but unused - the stream names allocations by index and the kernel decides where memory is.
namespace process::win32k::dxg {

namespace {

using namespace layout;
namespace status = dxgk::status;

class Locked {
 public:
  explicit Locked(Session& s) : mutex_(s.state().lock) { mutex_.lock(); }
  ~Locked() { mutex_.unlock(); }
  Locked(const Locked&) = delete;
  Locked& operator=(const Locked&) = delete;

 private:
  kernel::Mutex& mutex_;
};

// --- Contexts -------------------------------------------------------------------------------------------------------------------------------------------------

uint32_t le32_at(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }

uint32_t create_context_common(Session& s, Call& call, uint64_t arg, bool with_buffers) {
  UserBlock b;
  if (!b.load(call, arg, with_buffers ? sizeof_create_context : sizeof_create_context_virtual)) [[unlikely]] return load_failure(arg);
  const dxgk::Handle device = b.u32(0);
  const uint32_t node = b.u32(4), affinity = b.u32(8);
  if (device == 0) return kStatusInvalidParameter;
  if (node != 0 || affinity > 1) return kStatusInvalidParameter;      // (one engine)
  const uint32_t hint = b.u32(28);
  if (hint == TCOS_GL_CLIENTHINT_OPENGL) {
    // An OpenGL context: a virtual context (CreateContextVirtual), the private data TcosGlCreateData. The OpenGL service makes the context, the kernel
    // records it with ClientHint OpenGL and the service's context handle (gl_token).
    if (with_buffers) return kStatusInvalidParameter;
    const uint64_t data = b.u64(16);
    const uint32_t size = b.u32(24);
    if (data == 0 || size != sizeof(TcosGlCreateData)) return kStatusInvalidParameter;
    uint8_t raw[sizeof(TcosGlCreateData)];
    if (!call.read(data, ByteView(raw, sizeof(raw)))) return kStatusAccessViolation;
    TcosGlCreateData create_data{};
    create_data.major = le32_at(raw + 0);
    create_data.minor = le32_at(raw + 4);
    create_data.flags = le32_at(raw + 8);
    create_data.share = le32_at(raw + 12);
    Locked g(s);
    ProcessState& ps = s.state();
    if (!ps.find_device(device)) [[unlikely]] return status::kInvalidHandle;
    uint32_t share_token = 0;
    if (create_data.share != 0) {
      ContextRecord* other = ps.find_context(create_data.share);
      if (!other || !other->gl) [[unlikely]] return status::kInvalidHandle;
      share_token = other->gl_token;
    }
    const GlDxgHooks* hooks = gl_hooks();
    if (!hooks || !hooks->create_context) return kStatusNotSupported;
    uint32_t gl_token = 0;
    uint32_t st = hooks->create_context(s.pid(), create_data.major, create_data.minor, create_data.flags, share_token, &gl_token);
    if (st != status::kSuccess) [[unlikely]] return st;
    dxgk::Handle context = 0;
    st = s.kernel().create_context(s.pid(), device, dxgk::ContextPriority::Normal, &context, dxgk::ClientHint::OpenGL, gl_token);
    if (st != status::kSuccess) [[unlikely]] {
      if (hooks->destroy_context) (void)hooks->destroy_context(s.pid(), gl_token);
      return st;
    }
    ContextRecord rec;
    rec.context = context;
    rec.device = device;
    rec.gl = true;
    rec.gl_token = gl_token;
    const bool wrote = put32(call, arg, 32, context);
    if (!wrote || !ps.contexts.push_back(rec)) {
      s.kernel().destroy_context(s.pid(), context);
      if (hooks->destroy_context) (void)hooks->destroy_context(s.pid(), gl_token);
      return wrote ? status::kNoMemory : kStatusAccessViolation;
    }
    if (hooks->bind_context) hooks->bind_context(s.pid(), device, context, gl_token);
    return status::kSuccess;
  }
  Locked g(s);
  ProcessState& ps = s.state();
  if (!ps.find_device(device)) [[unlikely]] return status::kInvalidHandle;
  dxgk::Handle context = 0;
  uint32_t st = s.kernel().create_context(s.pid(), device, dxgk::ContextPriority::Normal, &context);
  if (st != status::kSuccess) [[unlikely]] return st;
  ContextRecord rec;
  rec.context = context;
  rec.device = device;
  if (with_buffers && map_user_region(call, kContextRegionBytes, &rec.region_base)) rec.region_size = kContextRegionBytes;
  const bool mapped = rec.region_size != 0;
  bool wrote = put32(call, arg, 32, context);
  if (with_buffers) {
    const uint64_t base = rec.region_base;
    wrote = wrote && put64(call, arg, 40, base) && put32(call, arg, 48, mapped ? static_cast<uint32_t>(kCommandBufferBytes) : 0) &&
            put64(call, arg, 56, mapped ? base + kAllocationListOffset : 0) && put32(call, arg, 64, mapped ? kAllocationListEntries : 0) &&
            put64(call, arg, 72, mapped ? base + kPatchListOffset : 0) && put32(call, arg, 80, mapped ? kPatchListEntries : 0) && put64(call, arg, 88, 0);
  }
  if (!wrote || !ps.contexts.push_back(rec)) {
    unmap_user_region(call, rec.region_base, rec.region_size);
    s.kernel().destroy_context(s.pid(), context);
    return wrote ? status::kNoMemory : kStatusAccessViolation;
  }
  return status::kSuccess;
}

uint32_t create_context(Session& s, Call& call, uint64_t arg) { return create_context_common(s, call, arg, true); }
uint32_t create_context_virtual(Session& s, Call& call, uint64_t arg) { return create_context_common(s, call, arg, false); }

uint32_t destroy_context(Session& s, Call& call, uint64_t arg) {
  UserBlock b;
  if (!b.load(call, arg, sizeof_handle)) [[unlikely]] return load_failure(arg);
  const dxgk::Handle context = b.u32(0);
  if (context == 0) return kStatusInvalidParameter;
  Locked g(s);
  ProcessState& ps = s.state();
  bool gl = false;
  uint32_t gl_token = 0;
  if (ContextRecord* rec = ps.find_context(context)) {
    gl = rec->gl;
    gl_token = rec->gl_token;
  }
  // The GL context goes first: its recorded stream is flushed and its objects are given back before the transport context goes away.
  if (gl) {
    const GlDxgHooks* hooks = gl_hooks();
    if (hooks && hooks->destroy_context) (void)hooks->destroy_context(s.pid(), gl_token);
  }
  const uint32_t st = s.kernel().destroy_context(s.pid(), context);
  if (st != status::kSuccess) [[unlikely]] return st;
  for (uint64_t i = 0; i < ps.contexts.count(); ++i)
    if (ps.contexts[i].context == context) {
      unmap_user_region(call, ps.contexts[i].region_base, ps.contexts[i].region_size);
      ps.contexts.remove_at(i);
      break;
    }
  return status::kSuccess;
}

// A context has two priorities, both -7 .. 7 and both kept for the Get calls: the one of D3DKMTSetContextSchedulingPriority, which the GPU scheduler
// (docs/GpuScheduling.md) takes as the weight of the context's work against other processes', and the one inside its process of
// D3DKMTSetContextInProcessSchedulingPriority, which orders the process's contexts.
constexpr int32_t kMinPriority = -7, kMaxPriority = 7;
constexpr uint32_t kStatusPrivilegeNotHeld = 0xC0000061u;

uint32_t get_priority(Session& s, Call& call, uint64_t arg, bool in_process) {
  UserBlock b;
  if (!b.load(call, arg, sizeof_context_priority)) [[unlikely]] return load_failure(arg);
  if (b.u32(0) == 0) return kStatusInvalidParameter;
  Locked g(s);
  ContextRecord* c = s.state().find_context(b.u32(0));
  if (!c) [[unlikely]] return status::kInvalidHandle;
  return put32(call, arg, 4, static_cast<uint32_t>(in_process ? c->in_process_priority : c->priority)) ? status::kSuccess : kStatusAccessViolation;
}

uint32_t set_priority(Session& s, Call& call, uint64_t arg, bool in_process) {
  UserBlock b;
  if (!b.load(call, arg, sizeof_context_priority)) [[unlikely]] return load_failure(arg);
  if (b.u32(0) == 0) return kStatusInvalidParameter;
  const int32_t priority = b.i32(4);
  if (priority < kMinPriority || priority > kMaxPriority) return kStatusInvalidParameter;
  Locked g(s);
  ContextRecord* c = s.state().find_context(b.u32(0));
  if (!c) [[unlikely]] return status::kInvalidHandle;
  const uint32_t st = s.kernel().set_context_priority(s.pid(), c->context, priority, in_process);
  if (st != status::kSuccess) [[unlikely]] return st;
  (in_process ? c->in_process_priority : c->priority) = priority;
  return status::kSuccess;
}

uint32_t get_context_priority(Session& s, Call& call, uint64_t arg) { return get_priority(s, call, arg, false); }
uint32_t set_context_priority(Session& s, Call& call, uint64_t arg) { return set_priority(s, call, arg, false); }
uint32_t get_in_process_priority(Session& s, Call& call, uint64_t arg) { return get_priority(s, call, arg, true); }
uint32_t set_in_process_priority(Session& s, Call& call, uint64_t arg) { return set_priority(s, call, arg, true); }

// D3DKMTSetProcessSchedulingPriorityClass(HANDLE process, D3DKMT_SCHEDULINGPRIORITYCLASS) and its Get (which writes the class through its second argument): the
// class of all of a process's GPU work, IDLE (0) .. REALTIME (5). The handle is a process handle (the pseudo-handle of the caller included). As with the CPU's
// realtime class here (NtSetInformationProcess), no privilege is asked for REALTIME: the scheduler's wait bound keeps every other process moving under it.
bool target_process(Call& call, uint64_t handle, uint64_t* pid) {
  if (static_cast<uint32_t>(handle) == 0xFFFFFFFFu) {      // (the pseudo-handle, also as a 32-bit program passes it)
    *pid = call.pid();
    return true;
  }
  bool exited = false;
  uint32_t code = 0;
  return windowsabi::process_handle_info(call.process(), handle, &exited, &code, pid) && !exited;
}

uint32_t set_process_class(Session& s, Call& call, uint64_t handle) {
  const uint32_t priority_class = call.arg32(1);
  uint64_t pid = 0;
  if (!target_process(call, handle, &pid)) [[unlikely]] return status::kInvalidHandle;
  if (priority_class >= gpusched::kPriorityClasses) return kStatusInvalidParameter;
  return s.kernel().set_process_priority_class(pid, static_cast<gpusched::PriorityClass>(priority_class));
}

uint32_t get_process_class(Session& s, Call& call, uint64_t handle) {
  const uint64_t out = call.arg(1);
  uint64_t pid = 0;
  if (!target_process(call, handle, &pid)) [[unlikely]] return status::kInvalidHandle;
  if (!out) return kStatusInvalidParameter;
  gpusched::PriorityClass priority_class = gpusched::PriorityClass::Normal;
  const uint32_t st = s.kernel().get_process_priority_class(pid, &priority_class);
  if (st != status::kSuccess) [[unlikely]] return st;
  return call.write_u32(out, static_cast<uint32_t>(priority_class)) ? status::kSuccess : kStatusAccessViolation;
}

// --- Render ---------------------------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kRenderNullRendering = 1u << 3, kRenderKm = 1u << 5;

uint32_t render(Session& s, Call& call, uint64_t arg) {
  UserBlock b;
  if (!b.load(call, arg, sizeof_render_head)) [[unlikely]] return load_failure(arg);
  const dxgk::Handle context = b.u32(0);
  const uint32_t offset = b.u32(4), length = b.u32(8), allocation_count = b.u32(12), patch_count = b.u32(16);
  const uint32_t flags = b.u32(68);
  if (context == 0) return kStatusInvalidParameter;
  if (b.u32(80) != 0 || (flags & kRenderKm)) return kStatusNotSupported;      // broadcast contexts; kernel-mode rendering
  if (length == 0 || length % 4 != 0 || offset > kCommandBufferBytes || length > kCommandBufferBytes - offset) return kStatusInvalidParameter;
  if (allocation_count > kAllocationListEntries || patch_count > kPatchListEntries) return kStatusInvalidParameter;

  Locked g(s);
  ContextRecord* rec = s.state().find_context(context);
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (rec->region_size == 0) return kStatusInvalidParameter;      // (a virtual context has no DMA buffer)
  // Copies out of the caller's buffers: what is run is what was read here.
  ByteBuffer commands(s.allocator());
  if (!commands.put_zeros(length)) [[unlikely]] return status::kNoMemory;
  if (!call.read(rec->region_base + offset, commands.writable_view())) return kStatusAccessViolation;
  List<dxgk::Handle> allocations(s.allocator());
  for (uint32_t i = 0; i < allocation_count; ++i) {
    uint32_t handle = 0;
    if (!call.read_u32(element_address(rec->region_base + kAllocationListOffset, i, 8), &handle) || !allocations.push_back(handle)) return kStatusAccessViolation;
  }
  const uint32_t st = (flags & kRenderNullRendering) ? status::kSuccess
                                                       : s.kernel().render(s.pid(), context, commands.view(), ArrayView<const dxgk::Handle>(allocations.view()));
  if (st != status::kSuccess) [[unlikely]] return st;
  // The driver goes on with the same buffers (the commands are copied; nothing is left in them that the kernel needs).
  const uint64_t base = rec->region_base;
  const bool wrote = put64(call, arg, 24, base) && put32(call, arg, 32, static_cast<uint32_t>(kCommandBufferBytes)) && put64(call, arg, 40, base + kAllocationListOffset) &&
                     put32(call, arg, 48, kAllocationListEntries) && put64(call, arg, 56, base + kPatchListOffset) && put32(call, arg, 64, kPatchListEntries);
  return wrote ? status::kSuccess : kStatusAccessViolation;
}

// --- Present ---------------------------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kPresentBlt = 1u << 0, kPresentColorFill = 1u << 1, kPresentFlip = 1u << 2, kPresentDstRectValid = 1u << 6, kPresentSrcRectValid = 1u << 7;
// (this system's own: a flip into a window that goes on showing the source where it is - a window picture, Win32kWindowPictures.hpp -; hDestination is then the
// fence the program's queue raises after each frame's copy into the source, or 0)
constexpr uint32_t kPresentTcosPicture = 1u << 30;

// A flip into a window that is one of the desktop's (win32k redirects it): the back buffer goes into the window's surface (one copy, at the client area) instead of onto
// the display, and the desktop composites it like any window. Locks in the order the process exit hook takes them (the system lock, the session's, then the kernel's
// inside lock()/unlock()), so that the view of the back buffer stays valid while it is copied. False in *handled: not such a window (the flip goes to the display).
uint32_t present_to_window(Session& s, dxgk::Handle source, uint32_t window, bool* handled) {
  *handled = false;
  user_misc::SystemLock system;
  if (!user::window_redirected_locked(window)) return status::kSuccess;
  *handled = true;
  Locked g(s);
  dxgk::AllocationInfo info;
  uint32_t st = s.kernel().query_allocation(s.pid(), source, &info);
  if (st != status::kSuccess) [[unlikely]] return st;
  const dxgk::Format f = info.desc.format;
  if (!dxgk::is_plain_bgra(f) && !dxgk::is_rgba_order(f) && f != dxgk::Format::X8R8G8B8) return kStatusNotSupported;
  dxgk::LockResult view;
  st = s.kernel().lock(s.pid(), source, dxgk::kLockReadOnly, 0, &view);
  if (st != status::kSuccess) [[unlikely]] return st;
  user::present_to_window_locked(window, view.data, info.desc.width, info.desc.height, view.pitch, dxgk::is_rgba_order(f));
  return s.kernel().unlock(s.pid(), source);
}

uint32_t present(Session& s, Call& call, uint64_t arg) {
  UserBlock b;
  if (!b.load(call, arg, sizeof_present_head)) [[unlikely]] return load_failure(arg);
  const dxgk::Handle first = b.u32(0);
  const dxgk::Handle source = b.u32(20), destination = b.u32(24);
  const uint32_t flags = b.u32(88);
  // An OpenGL context presents its own frame: swap or flush its window surface (D3DKMTPresent with TCOS_GL_PRESENT_FLAG).
  if (first != 0) {
    bool is_gl = false;
    uint32_t gl_token = 0;
    {
      Locked g(s);
      if (ContextRecord* rec = s.state().find_context(first))
        if (rec->gl) {
          is_gl = true;
          gl_token = rec->gl_token;
        }
    }
    if (is_gl) {
      const uint64_t window = b.u64(8);
      const uint32_t width = b.u32(TCOS_GL_PRESENT_WIDTH_OFFSET), height = b.u32(TCOS_GL_PRESENT_HEIGHT_OFFSET);
      if ((flags & (TCOS_GL_PRESENT_FLIP | TCOS_GL_PRESENT_FLAG)) != (TCOS_GL_PRESENT_FLIP | TCOS_GL_PRESENT_FLAG) || window == 0 || window > 0xFFFFFFFFu ||
          width > 16384 || height > 16384)
        return kStatusInvalidParameter;
      const GlDxgHooks* hooks = gl_hooks();
      if (!hooks || !hooks->present) return kStatusNotSupported;
      uint32_t result = 0;
      const uint32_t st = hooks->present(s, call, first, gl_token, window, width, height, &result);
      if (st != status::kSuccess) [[unlikely]] return st;
      return put32(call, arg, TCOS_GL_PRESENT_RESULT_OFFSET, result) ? status::kSuccess : kStatusAccessViolation;
    }
  }
  if (first == 0 || source == 0) return kStatusInvalidParameter;
  if (b.u32(16) != 0) return kStatusInvalidParameter;      // VidPnSourceId (one source)
  if (flags & kPresentColorFill) return kStatusNotSupported;
  const bool blt = (flags & kPresentBlt) != 0, flip = (flags & kPresentFlip) != 0;
  if (blt == flip) return kStatusInvalidParameter;      // exactly one of the two
  const uint64_t window = b.u64(8);
  if (flags & kPresentTcosPicture) {
    if (!flip || window == 0 || window > 0xFFFFFFFFu) return kStatusInvalidParameter;
    user_misc::SystemLock system;
    Locked g(s);
    return pictures::present_locked(s.kernel(), s.pid(), source, destination, static_cast<uint32_t>(window));
  }
  if (flip && window != 0 && window <= 0xFFFFFFFFu) {
    bool handled = false;
    const uint32_t st = present_to_window(s, source, static_cast<uint32_t>(window), &handled);
    if (handled) return st;
  }
  if (blt && destination == 0) return kStatusInvalidParameter;
  dxgk::PresentArgs args;
  args.source = source;
  args.destination = blt ? destination : 0;
  if (flags & kPresentSrcRectValid) {
    const int32_t l = b.i32(48), t = b.i32(52), r = b.i32(56), bo = b.i32(60);
    if (l < 0 || t < 0 || r <= l || bo <= t) return kStatusInvalidParameter;
    args.source_rect = {l, t, static_cast<uint32_t>(r - l), static_cast<uint32_t>(bo - t)};
  }
  bool have_dest = false;
  int32_t dest_l = 0, dest_t = 0, dest_w = 0, dest_h = 0;
  if (flags & kPresentDstRectValid) {
    const int32_t l = b.i32(32), t = b.i32(36), r = b.i32(40), bo = b.i32(44);
    if (l < 0 || t < 0 || r <= l || bo <= t) return kStatusInvalidParameter;
    have_dest = true;
    dest_l = l, dest_t = t, dest_w = r - l, dest_h = bo - t;
    args.dest_x = l;
    args.dest_y = t;
  }
  if (have_dest) {
    // The copy is not stretched: the destination rectangle has the size of the source rectangle (the whole source when none is given).
    uint32_t w = args.source_rect.width, h = args.source_rect.height;
    if (!(flags & kPresentSrcRectValid)) {
      dxgk::AllocationInfo info;
      const uint32_t st = s.kernel().query_allocation(s.pid(), source, &info);
      if (st != status::kSuccess) [[unlikely]] return st;
      w = info.desc.width, h = info.desc.height;
    }
    if (static_cast<uint32_t>(dest_w) != w || static_cast<uint32_t>(dest_h) != h) return kStatusNotSupported;
    (void)dest_l, (void)dest_t;
  }
  Locked g(s);
  dxgk::Handle context = first;
  if (!s.state().find_context(context)) {
    // (the first field is a device handle in the old form of the call: the device's first context then)
    context = 0;
    if (s.state().find_device(first))
      for (ContextRecord& c : s.state().contexts.view())
        if (c.device == first) {
          context = c.context;
          break;
        }
    if (!context) [[unlikely]] return status::kInvalidHandle;
  }
  return s.kernel().present(s.pid(), context, args);
}

// --- Escape -----------------------------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kEscapeDriverPrivate = 0;

uint32_t escape(Session& s, Call& call, uint64_t arg) {
  UserBlock b;
  if (!b.load(call, arg, sizeof_escape)) [[unlikely]] return load_failure(arg);
  const dxgk::Handle device = b.u32(4);
  const uint32_t type = b.u32(8);
  const uint64_t data = b.u64(16);
  const uint32_t size = b.u32(24);
  if (device == 0) return kStatusInvalidParameter;
  if (type != kEscapeDriverPrivate) return kStatusNotSupported;      // VidMm, VidSch, DMM, TDR control ... are Windows' own escapes
  if (data == 0 || size == 0 || size > kMaxEscapeData) return kStatusInvalidParameter;
  // (the request in a buffer the kernel can keep: the bytes a WriteBuffers escape brings - a game's constants, megabytes for every list - stay in it until
  // they are written into their buffers, where they would be copied for the hand-over and again for the queue)
  SharedPointer<ByteBuffer> kept = SharedPointer<ByteBuffer>::make(s.allocator(), s.allocator());
  if (!kept) [[unlikely]] return status::kNoMemory;
  ByteBuffer& request = *kept;
  ByteBuffer reply(s.allocator());
  if (!read_blob(call, data, size, &request, kMaxEscapeData)) return kStatusAccessViolation;
  {
    // The OpenGL escapes (TCOS_GL_OP_*): their own hook runs them, with the process's memory (src/OpenGl/GlTransport.h).
    ByteReader peek(request.view());
    const uint32_t gl_op = peek.le32();
    if (peek.ok() && gl_op >= TCOS_GL_OP_EXECUTE && gl_op <= TCOS_GL_OP_LAST) {
      const GlDxgHooks* hooks = gl_hooks();
      if (!hooks || !hooks->escape) return kStatusNotSupported;
      return hooks->escape(s, call, data, size, request.view());
    }
  }
  {
    // A realtime context puts a process's work before everybody else's: as on Windows (a GLOBAL_REALTIME queue of Direct3D 12), only for a process whose token
    // has SeIncreaseBasePriorityPrivilege, enabled. An administrator's has it, disabled until the program enables it; a Linux process has no token.
    constexpr uint32_t kSeIncreaseBasePriorityPrivilege = 14;
    ByteReader peek(request.view());
    const uint32_t op = peek.le32();
    peek.skip(4);
    const uint32_t on = peek.le32();
    if (peek.ok() && op == static_cast<uint32_t>(dxgk::EscapeOp::SetContextRealtime) && on == 1 &&
        (call.process().abi() != SyscallAbi::Windows || !windowsabi::caller_privilege_enabled(call.process(), kSeIncreaseBasePriorityPrivilege)))
      return kStatusPrivilegeNotHeld;
  }
  // (not cleared: the kernel writes every byte of the reply below reply_bytes, and only those go back - Kernel::escape)
  if (!reply.append_unwritten(size)) [[unlikely]] return status::kNoMemory;
  uint32_t reply_bytes = 0;
  const uint32_t st = s.kernel().escape(s.pid(), device, request.view(), reply.writable_view(), &reply_bytes, &kept);
  if (st != status::kSuccess) [[unlikely]] return st;
  if (reply_bytes > size) [[unlikely]] return status::kInvalidDeviceState;
  // (the reply goes into the same buffer, as private driver data does)
  return reply_bytes == 0 || call.write(data, reply.view().first(reply_bytes)) ? status::kSuccess : kStatusAccessViolation;
}

// D3DKMTSubmitCommand on an OpenGL context (hContext@0, pCommands@8, CommandLength@16, pKept@24, KeptLength@32, KeptBase@40): the stream and the
// library's kept values copied and queued on the context, for the dxg-worker to run as one GL submission (src/OpenGl/GlTransport.h).
uint32_t submit_command(Session& s, Call& call, uint64_t arg) {
  UserBlock b;
  if (!b.load(call, arg, TCOS_GL_SUBMIT_BYTES)) [[unlikely]] return load_failure(arg);
  const dxgk::Handle context = b.u32(TCOS_GL_SUBMIT_HCONTEXT);
  const uint64_t commands = b.u64(TCOS_GL_SUBMIT_PCOMMANDS);
  const uint32_t length = b.u32(TCOS_GL_SUBMIT_COMMAND_LENGTH);
  const uint64_t kept_address = b.u64(TCOS_GL_SUBMIT_PKEPT);
  const uint32_t kept_length = b.u32(TCOS_GL_SUBMIT_KEPT_LENGTH);
  const uint64_t kept_base = b.u64(TCOS_GL_SUBMIT_KEPT_BASE);
  if (context == 0) return kStatusInvalidParameter;
  if (commands == 0 || length == 0 || length % 4 != 0 || length > dxgk::kMaxGlStreamBytes || kept_length > dxgk::kMaxGlKeptBytes) return kStatusInvalidParameter;
  if (kept_length != 0 && kept_address == 0) return kStatusInvalidParameter;
  Locked g(s);
  ContextRecord* rec = s.state().find_context(context);
  if (!rec) [[unlikely]] return status::kInvalidHandle;
  if (!rec->gl) [[unlikely]] return kStatusNotSupported;
  ByteBuffer words(s.allocator());
  if (!words.put_zeros(length) || !call.read(commands, words.writable_view())) return kStatusAccessViolation;
  ByteBuffer kept(s.allocator());
  if (kept_length != 0 && (!kept.put_zeros(kept_length) || !call.read(kept_address, kept.writable_view()))) return kStatusAccessViolation;
  const uint32_t st = s.kernel().submit_gl(s.pid(), rec->context, words.view(), kept_base, kept.view());
  if (st == status::kGraphicsTryAgainLater) {
    if (const GlDxgHooks* hooks = gl_hooks())
      if (hooks->submit_refused) hooks->submit_refused();
  }
  return st;
}

}  // namespace

void register_work() {
  using N = WindowsSyscallNumber;
  add<create_context>(N::NtGdiDdDDICreateContext);
  add<create_context_virtual>(N::NtGdiDdDDICreateContextVirtual);
  add<destroy_context>(N::NtGdiDdDDIDestroyContext);
  add<get_context_priority>(N::NtGdiDdDDIGetContextSchedulingPriority);
  add<set_context_priority>(N::NtGdiDdDDISetContextSchedulingPriority);
  add<get_in_process_priority>(N::NtGdiDdDDIGetContextInProcessSchedulingPriority);
  add<set_in_process_priority>(N::NtGdiDdDDISetContextInProcessSchedulingPriority);
  add<set_process_class>(N::NtGdiDdDDISetProcessSchedulingPriorityClass);
  add<get_process_class>(N::NtGdiDdDDIGetProcessSchedulingPriorityClass);
  add<render>(N::NtGdiDdDDIRender);
  add<present>(N::NtGdiDdDDIPresent);
  add<escape>(N::NtGdiDdDDIEscape);
  add<submit_command>(N::NtGdiDdDDISubmitCommand);
}

}  // namespace process::win32k::dxg
