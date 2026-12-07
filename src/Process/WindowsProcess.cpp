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
#include "Process/WindowsProcess.hpp"
#include "Process/WindowsStartup.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/Objects.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsDebug.hpp"
#include "Process/WindowsMemory.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0, kNotImplemented = 0xC0000002u, kAccessViolation = 0xC0000005u, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du,
                   kNoMemory = 0xC0000017u, kObjectNameNotFound = 0xC0000034u, kInvalidImageFormat = 0xC000007Bu, kNoResources = 0xC000009Au,
                   kNameTooLong = 0xC0000106u;
constexpr uint64_t kMaxImageBytes = 1ull << 30, kMaxEnvironmentBytes = 64 * 1024, kMaxStringBytes = 2 * 8192;
constexpr uint32_t kMaxEnvironmentEntries = 512, kCreateSuspended = 1, kInheritHandles = 2, kUseStdHandles = 4, kBreakawayFromJob = 8, kExplicitStdHandles = 0x10, kPseudoConsole = 0x20, kHasParent = 0x40, kHasHandleList = 0x80, kFreshConsole = 0x100, kDetachedProcess = 0x200,
                   kDebugStart = 0x400 /* DEBUG_PROCESS: made to be debugged from the start */,
                   kDebugObject = 0x800 /* the startup block names a debug object (at 96) the process is attached to as it is made: PS_ATTRIBUTE_DEBUG_OBJECT */,
                   kNoDebugInherit = 0x1000 /* PROCESS_CREATE_FLAGS_NO_DEBUG_INHERIT: the debugger does not debug the process's own children (DEBUG_ONLY_THIS_PROCESS) */,
                   kRuntimeData = 0x2000 /* the startup block has the runtime data (STARTUPINFO's lpReserved2, at 104, and cbReserved2, at 112) the child's parameters keep */;
constexpr uint64_t kMaxRuntimeData = 0xFFFF;      // (cbReserved2 is a WORD, and RuntimeData a UNICODE_STRING)

bool slot_of(uint64_t handle, uint64_t* slot) {
  if (handle == 0 || handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return false;
  *slot = handle / 4 - 1;
  return true;
}

// Reads a UNICODE_STRING into UTF-8. An absent string (address 0) is empty.
uint32_t read_text(Process& p, uint64_t address, String* out) {
  out->clear();
  if (address == 0) return kSuccess;
  uint8_t header[16];
  if (!p.read_user(address, ByteView(header, sizeof(header)))) return kAccessViolation;
  const uint64_t length = header[0] | (uint64_t{header[1]} << 8);
  uint64_t buffer = 0;
  for (uint32_t i = 0; i < 8; ++i) buffer |= uint64_t{header[8 + i]} << (8 * i);
  if (length % 2 != 0 || length > kMaxStringBytes) return kNameTooLong;
  if (length == 0) return kSuccess;
  uint8_t units[kMaxStringBytes];
  if (!p.read_user(buffer, ByteView(units, length))) return kAccessViolation;
  return util::append_utf8_from_utf16le(out, ConstByteView(units, length)) ? kSuccess : kNoMemory;
}

// The environment block (UTF-16 strings, an empty one at the end) as UTF-8 text with one NUL after each entry; `entries` counts them.
uint32_t read_environment(Process& p, uint64_t address, String* text, uint32_t* entries) {
  text->clear();
  *entries = 0;
  if (address == 0) return kSuccess;
  if (address % 2 != 0) return kInvalidParameter;
  String entry(p.files().allocator());
  uint8_t chunk[4096];
  uint8_t pending[2 * 4096];      // the UTF-16 bytes of the entry being read
  uint64_t pending_size = 0, total = 0;
  for (;;) {
    const uint64_t room = 4096 - (address & 4095);      // (up to the end of the page: the block may end right before unmapped memory)
    if (!p.read_user(address, ByteView(chunk, room))) return kAccessViolation;
    for (uint64_t i = 0; i + 1 < room; i += 2) {
      if (chunk[i] != 0 || chunk[i + 1] != 0) {
        if (pending_size + 2 > sizeof(pending)) return kNameTooLong;
        pending[pending_size++] = chunk[i];
        pending[pending_size++] = chunk[i + 1];
        continue;
      }
      if (pending_size == 0) return kSuccess;      // the empty string: the end of the block
      entry.clear();
      if (!util::append_utf8_from_utf16le(&entry, ConstByteView(pending, pending_size))) return kNoMemory;
      pending_size = 0;
      if (*entries >= kMaxEnvironmentEntries) return kNameTooLong;
      if (!text->append(entry.view()) || !text->push_back('\0')) return kNoMemory;
      ++*entries;
    }
    total += room;
    if (total > kMaxEnvironmentBytes) return kNameTooLong;
    address += room;
  }
}

}  // namespace

bool read_program_file(Process& p, StringView path, ByteBuffer* out, uint32_t* status) {
  String virtual_path(p.files().allocator());
  if (p.files().resolve(path, &virtual_path) != PathResult::Ok) { *status = kObjectNameNotFound; return false; }
  OpenFlags flags;
  flags.read = true;
  flags.must_not_be_directory = true;
  uint32_t slot = 0;
  if (p.files().open(virtual_path.view(), flags, &slot) != filesystem::Status::Ok) { *status = kObjectNameNotFound; return false; }
  OpenObject* file = p.files().object(slot);
  bool ok = false;
  const uint64_t size = file ? p.files().size_of(*file) : 0;
  if (size == 0 || size > kMaxImageBytes) {
    *status = size == 0 ? kInvalidImageFormat : kNoMemory;
  } else if (!out->put_zeros(size)) {
    *status = kNoMemory;
  } else {
    ByteView bytes = out->writable_view();
    ok = true;
    for (uint64_t done = 0; done < size && ok;) {
      uint64_t got = 0;
      const uint64_t want = size - done < (1u << 20) ? size - done : (1u << 20);
      if (p.files().read(*file, done, bytes.subview(done, want), &got) != filesystem::Status::Ok || got == 0) { *status = kInvalidImageFormat; ok = false; break; }
      done += got;
    }
  }
  p.files().close(slot);
  return ok;
}

// The subsystem field of a PE image's optional header (2: window program, 3: console program), 0 if the file is too short.
static uint32_t pe_subsystem(ConstByteView image) {
  ByteReader r(image);
  r.seek(0x3C);
  const uint32_t header = r.le32();
  if (!r.ok() || header > image.size()) return 0;
  r.seek(uint64_t{header} + 24 + 68);
  const uint16_t subsystem = r.le16();
  return r.ok() ? subsystem : 0;
}

namespace {

// A handle for the process object in the table, written to `at`. Consumes one reference of the object whatever happens.
uint32_t give_handle(Process& p, ObjectManager& objects, uint32_t object, uint64_t at, uint64_t* slot_out) {
  const int64_t slot = p.files().open_token(DescriptorKind::Process, object);
  if (slot < 0) { objects.release(object); return kNoResources; }
  *slot_out = uint64_t(slot);
  if (!p.write_user_u64(at, (uint64_t(slot) + 1) * 4)) {
    p.close_descriptor(uint64_t(slot));      // (releases the object)
    return kAccessViolation;
  }
  return kSuccess;
}

}  // namespace

bool process_handle_info(Process& p, uint64_t handle, bool* exited, uint32_t* code, uint64_t* pid) {
  uint64_t slot = 0;
  ObjectManager* objects = system_objects();
  if (!objects || !slot_of(handle, &slot) || p.files().kind(slot) != DescriptorKind::Process) return false;
  return objects->query_process(uint32_t(p.files().token(slot)), exited, code, pid) && !is_thread_id(*pid);      // (an object that stands for a thread of another program is no process)
}

bool process_handle_lacks(Process& p, uint64_t handle, uint32_t rights) {
  uint64_t slot = 0;
  if (!slot_of(handle, &slot) || p.files().kind(slot) != DescriptorKind::Process) return false;
  return (p.files().denied_access(slot) & rights) == rights;
}

bool names_own_process(Process& p, uint64_t handle) {
  if (handle == ~uint64_t{0}) return true;
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  return process_handle_info(p, handle, &exited, &code, &pid) && pid == p.id();
}

uint32_t terminate_process_handle(Process& p, uint64_t handle, uint32_t code, bool* handled) {
  bool exited = false;
  uint32_t old_code = 0;
  uint64_t pid = 0;
  *handled = process_handle_info(p, handle, &exited, &old_code, &pid);
  if (!*handled) return kInvalidHandle;
  if (process_handle_lacks(p, handle, 0x1)) return 0xC0000022u;      // no PROCESS_TERMINATE
  if (exited) return 0xC0000022u;      // STATUS_ACCESS_DENIED: it has ended
  if (pid == p.id()) { p.terminate(code); return kSuccess; }
  return p.runtime() && p.runtime()->terminate_process(pid, code) ? kSuccess : 0xC0000022u;
}

uint32_t resume_process_handle(Process& p, uint64_t handle, uint32_t* previous, bool* handled) {
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  *handled = process_handle_info(p, handle, &exited, &code, &pid);
  if (!*handled) return kInvalidHandle;
  *previous = 1;      // (it was suspended, or its count is already 0)
  if (exited || !p.runtime()) return kSuccess;
  if (p.runtime()->resume_process(pid)) return kSuccess;
  *previous = 0;
  return kSuccess;
}

static uint32_t create_user_process(Process& p, const SyscallRequest& r);
static uint32_t g_create_failure_line;      // (which check refused a call that answered STATUS_INVALID_PARAMETER, for the log)
static uint64_t g_create_failure_value;     // (and what it looked at: a handle of the list, with its kind and whether it is inheritable)
// (a program that cannot start its children is hard to follow: the reason goes to the system log)
uint32_t nt_create_user_process(Process& p, const SyscallRequest& r) {
  const uint32_t status = create_user_process(p, r);
  if (status != kSuccess) {
    char text[96] = "CreateProcess failed: status 0x";
    uint32_t n = 31;
    for (int shift = 28; shift >= 0; shift -= 4) text[n++] = "0123456789ABCDEF"[(status >> shift) & 15];
    if (status == kInvalidParameter) {
      const char* at = " (WindowsProcess.cpp:";
      while (*at) text[n++] = *at++;
      char digits[8];
      uint32_t d = 0;
      for (uint32_t v = g_create_failure_line; d == 0 || v; v /= 10) digits[d++] = char('0' + v % 10);
      while (d) text[n++] = digits[--d];
      text[n++] = ')';
      if (g_create_failure_value) {
        text[n++] = ' ';
        for (int shift = 44; shift >= 0; shift -= 4) text[n++] = "0123456789ABCDEF"[(g_create_failure_value >> shift) & 15];
        g_create_failure_value = 0;
      }
    }
    process_log(StringView(text, n));
  }
  return status;
}

static uint32_t create_user_process(Process& p, const SyscallRequest& r) {
  uint64_t cwd_at = 0, environment_at = 0, flags_arg = 0, pid_out = 0, tid_out = 0;
  uint64_t std_handles[3] = {}, startup_at = 0;
  if (!argument(p, r, 4, &cwd_at) || !argument(p, r, 5, &environment_at) || !argument(p, r, 6, &flags_arg) || !argument(p, r, 7, &pid_out) || !argument(p, r, 8, &tid_out) ||
      !argument(p, r, 9, &std_handles[0]) || !argument(p, r, 10, &std_handles[1]) || !argument(p, r, 11, &std_handles[2]) || !argument(p, r, 12, &startup_at))
    return kAccessViolation;
  ObjectManager* objects = system_objects();
  IProcessRuntime* runtime = p.runtime();
  if (!objects || !runtime || !p.files().attached()) return kNotImplemented;
  if (r.args[0] == 0 || r.args[1] == 0) return (g_create_failure_line = __LINE__, kInvalidParameter);
  allocators::IAllocator& allocator = p.files().allocator();
  String image_path(allocator), command_line(allocator), directory(allocator), environment(allocator), world_directory(allocator);
  uint32_t status = read_text(p, r.args[2], &image_path);
  if (status == kSuccess) status = read_text(p, r.args[3], &command_line);
  if (status == kSuccess) status = read_text(p, cwd_at, &directory);
  uint32_t entry_count = 0;
  if (status == kSuccess) status = read_environment(p, environment_at, &environment, &entry_count);
  if (status != kSuccess) [[unlikely]] return status;
  if (image_path.empty()) return (g_create_failure_line = __LINE__, kInvalidParameter);
  if (directory.empty() ? !world_directory.assign(p.files().cwd()) : p.files().resolve(directory.view(), &world_directory) != PathResult::Ok) return kObjectNameNotFound;
  ByteBuffer image(allocator);
  if (!read_program_file(p, image_path.view(), &image, &status)) return status;
  String program_virtual(allocator), program_file(allocator);      // (where the child's own DLLs are looked for; a failure here only leaves the parent's search)
  if (p.files().resolve(image_path.view(), &program_virtual) != PathResult::Ok || !p.files().host_path_of(program_virtual.view(), &program_file)) program_file.clear();
  StringView entries[kMaxEnvironmentEntries];
  uint32_t found = 0;
  for (uint64_t at = 0; at < environment.size() && found < entry_count;) {
    const StringView rest = environment.view().without_prefix(at);
    const uint64_t length = rest.find('\0');
    entries[found++] = rest.first(length);
    at += length + 1;
  }
  // The startup block: ULONG size, flags, x, y, xsize, ysize, xchars, ychars, fill, show, console flags, reserved; HANDLE console; PUNICODE_STRING title, desktop.
  String startup_title(allocator), startup_desktop(allocator);
  ByteBuffer runtime_data(allocator);
  uint32_t startup_words[12] = {};
  uint64_t startup_console = 0, parent_handle = 0, list_at = 0, debug_object = 0;
  uint32_t list_count = 0;
  if ((flags_arg & kDebugObject) && startup_at == 0) [[unlikely]] return (g_create_failure_line = __LINE__, kInvalidParameter);
  if (startup_at != 0) {
    uint8_t block[48 + 24 + 24];
    if (!p.read_user(startup_at, ByteView(block, sizeof(block)))) return kAccessViolation;
    for (uint32_t i = 0; i < 8; ++i) { parent_handle |= uint64_t{block[72 + i]} << (8 * i); list_at |= uint64_t{block[80 + i]} << (8 * i); }
    list_count = block[88] | (uint32_t{block[89]} << 8) | (uint32_t{block[90]} << 16) | (uint32_t{block[91]} << 24);
    for (uint32_t i = 0; i < 12; ++i) startup_words[i] = block[4 * i] | (uint32_t{block[4 * i + 1]} << 8) | (uint32_t{block[4 * i + 2]} << 16) | (uint32_t{block[4 * i + 3]} << 24);
    uint64_t pointers[3] = {};
    for (uint32_t k = 0; k < 3; ++k) for (uint32_t i = 0; i < 8; ++i) pointers[k] |= uint64_t{block[48 + 8 * k + i]} << (8 * i);
    startup_console = pointers[0];
    if ((flags_arg & kDebugObject) && !p.read_user_u64(startup_at + 96, &debug_object)) [[unlikely]] return kAccessViolation;
    status = read_text(p, pointers[1], &startup_title);
    if (status == kSuccess) status = read_text(p, pointers[2], &startup_desktop);
    if (status != kSuccess) [[unlikely]] return status;
    if (flags_arg & kRuntimeData) {      // the block the C runtime hands its child (the descriptors it inherits), copied as it is
      uint64_t runtime_at = 0, runtime_size = 0;
      if (!p.read_user_u64(startup_at + 104, &runtime_at) || !p.read_user_u64(startup_at + 112, &runtime_size)) [[unlikely]] return kAccessViolation;
      runtime_size &= 0xFFFFFFFFu;      // (a ULONG, then a reserved one)
      if (runtime_size > kMaxRuntimeData) [[unlikely]] return (g_create_failure_line = __LINE__, kInvalidParameter);
      if (runtime_at != 0 && runtime_size != 0) {
        if (!runtime_data.append_unwritten(runtime_size)) [[unlikely]] return kNoMemory;
        if (!p.read_user(runtime_at, runtime_data.writable_view())) [[unlikely]] return kAccessViolation;
      }
    }
  }
  ChildSpec spec;
  spec.startup.flags = startup_words[1]; spec.startup.x = startup_words[2]; spec.startup.y = startup_words[3]; spec.startup.x_size = startup_words[4]; spec.startup.y_size = startup_words[5];
  spec.startup.x_chars = startup_words[6]; spec.startup.y_chars = startup_words[7]; spec.startup.fill_attribute = startup_words[8]; spec.startup.show_window = startup_words[9];
  spec.startup.console_flags = startup_words[10]; spec.startup.process_group = startup_words[11]; spec.startup.console_handle = startup_console;
  spec.startup.title = startup_title.view();
  spec.startup.desktop = startup_desktop.view();
  spec.startup.runtime_data = runtime_data.view();
  spec.pid = runtime->allocate_process_id();
  if (spec.pid == 0) return kNoResources;
  debug_forget_process(spec.pid);      // (an id that comes round again names a new program)
  spec.image = image.view();
  spec.image_path = image_path.view();
  spec.program_file = program_file.view();
  spec.command_line = command_line.view();
  spec.working_directory = world_directory.view();
  spec.environment = ArrayView<const StringView>(entries, found);
  // A debugged program's child is attached before it runs, as is one made with a debug object of the caller's (which wins: it is the debugger the caller asked for).
  const bool own_debugger = (flags_arg & kDebugObject) != 0;
  if (own_debugger) {
    uint64_t debug_slot = 0;
    if (!slot_of(debug_object, &debug_slot) || p.files().kind(debug_slot) == DescriptorKind::Closed) [[unlikely]] return kInvalidHandle;
    if (p.files().kind(debug_slot) != DescriptorKind::DebugObject) [[unlikely]] return 0xC0000024u;      // STATUS_OBJECT_TYPE_MISMATCH
  }
  const bool debug_child = !own_debugger && debug_wants_child(p.id());
  spec.suspended = (flags_arg & kCreateSuspended) != 0 || debug_child || own_debugger;
  spec.startup.debugged = (flags_arg & kDebugStart) != 0 || debug_child || own_debugger;      // (its parameters lack PROCESS_PARAMS_IMAGE_KEY_MISSING, as on Windows)
  spec.inherit_handles = (flags_arg & kInheritHandles) != 0;
  uint64_t parent_pid = p.id();
  if (flags_arg & kHasParent) {      // PROC_THREAD_ATTRIBUTE_PARENT_PROCESS: a process that may have children made for it
    bool exited = false;
    uint32_t code = 0;
    if (!names_own_process(p, parent_handle)) {
      if (!process_handle_info(p, parent_handle, &exited, &code, &parent_pid)) return kInvalidHandle;
      if (process_handle_lacks(p, parent_handle, 0x80)) return 0xC0000022u;      // no PROCESS_CREATE_PROCESS
      if (exited) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
    }
  }
  if (flags_arg & kHasHandleList) {      // PROC_THREAD_ATTRIBUTE_HANDLE_LIST: the child inherits those handles only
    if (!spec.inherit_handles || list_count == 0 || list_count > ChildSpec::kMaxInheritList) return (g_create_failure_line = __LINE__, kInvalidParameter);
    spec.restrict_inherit = true;
    for (uint32_t i = 0; i < list_count; ++i) {
      uint64_t handle = 0, slot = 0;
      if (!p.read_user_u64(list_at + 8 * uint64_t{i}, &handle)) return kAccessViolation;
      if (!slot_of(handle, &slot) || p.files().kind(slot) == DescriptorKind::Closed || (parent_pid == p.id() && !p.files().inheritable(slot))) {
        g_create_failure_value = handle | (uint64_t(slot_of(handle, &slot) ? uint32_t(p.files().kind(slot)) : 0xFFu) << 32) | (uint64_t(slot_of(handle, &slot) && p.files().inheritable(slot)) << 40);
        return (g_create_failure_line = __LINE__, kInvalidParameter);
      }
      spec.inherit_list[spec.inherit_list_count++] = slot;
    }
  }
  if (flags_arg & kExplicitStdHandles) {
    // The three values are what the child's process parameters get: the ones of the startup information (kUseStdHandles), or the parent's own. What the child can do with them
    // depends on what it inherits: with nothing inherited, a console program still gets copies of the parent's standard handles, a window program gets none; handles that mean
    // nothing in a child (a console for a window program, any when it has to do without) become 0. A value that names nothing in the parent is passed on as it is.
    const bool use_startup = (flags_arg & kUseStdHandles) != 0, detached = (flags_arg & kDetachedProcess) != 0, inherit = spec.inherit_handles;
    const bool window_program = pe_subsystem(image.view()) == 2;      // IMAGE_SUBSYSTEM_WINDOWS_GUI
    spec.use_std_handles = true;
    for (uint32_t i = 0; i < 3; ++i) {
      uint64_t value = std_handles[i], slot = 0;
      const bool known = slot_of(value, &slot) && p.files().kind(slot) != DescriptorKind::Closed;
      const DescriptorKind kind = known ? p.files().kind(slot) : DescriptorKind::Closed;
      const bool console = kind == DescriptorKind::ConsoleInput || kind == DescriptorKind::ConsoleOutput || kind == DescriptorKind::ConsoleError;
      // (a console handle the parent names in its PROC_THREAD_ATTRIBUTE_HANDLE_LIST is a handle like any other, as since Windows 8: a window program keeps it, and writing to it
      // reaches the parent's console. Chromium hands its children its standard error this way, and their C runtime fails on a write to a standard handle that is not there.)
      bool listed = false;
      for (uint32_t k = 0; k < spec.inherit_list_count && known; ++k) listed |= spec.inherit_list[k] == slot;
      if (use_startup) {
        if (!inherit || (window_program && console && !listed)) value = 0;
      } else if (detached) {
        value = 0;
      } else if (!inherit) {
        if (window_program || !known) value = 0; else spec.copy_std[i] = true;
      } else if (window_program && console) {
        value = 0;
      }
      if ((flags_arg & (kPseudoConsole | kFreshConsole)) && !window_program && !detached && (value == 0 || spec.copy_std[i] || ((flags_arg & kFreshConsole) && console))) {      // a pseudo console, or a console that is new, is the console of the child: its handles stand in
        if (value == 0 || console) { value = (uint64_t{i} + 1) * 4; spec.copy_std[i] = false; spec.console_std[i] = true; }
      }
      spec.std_handles[i] = value;
    }
  } else {
    spec.use_std_handles = (flags_arg & kUseStdHandles) != 0;
    if (spec.use_std_handles) {
      for (uint32_t i = 0; i < 3; ++i) {
        uint64_t slot = 0;
        if (!slot_of(std_handles[i], &slot) || p.files().kind(slot) == DescriptorKind::Closed) {
          if (std_handles[i] == 0 || std_handles[i] == ~uint64_t{0}) { spec.std_handles[i] = std_handles[i]; continue; }      // none
          return kInvalidHandle;
        }
        if (slot > 2 && (!spec.inherit_handles || !p.files().inheritable(slot))) return kInvalidHandle;      // (the child only has what it inherits)
        spec.std_handles[i] = std_handles[i];
      }
    }
  }
  objects->process_image_note(spec.pid, image_path.view());
  const ObjectManager::Created created = objects->create_process(spec.pid);
  if (created.id == 0) return created.status;
  // The thread handle is an object of its own for the main thread (see remote_thread_handle), signalled when that thread ends. A Linux program's main thread has the
  // process's id, so there the process object stands for it as well.
  const bool windows_child = abi_for_executable(exe::identify_executable(spec.image.at_most(exe::kIdentifyBytes))) == SyscallAbi::Windows;
  const uint64_t main_tid = windows_child ? windows_main_thread_id(spec.pid) : spec.pid;
  ObjectManager::Created thread_object = created;
  if (windows_child) {
    thread_object = objects->create_process(main_tid);
    if (thread_object.id == 0) [[unlikely]] { objects->release(created.id); return thread_object.status; }
  }
  const uint32_t joined = objects->job_inherit(p.id(), spec.pid, (flags_arg & kBreakawayFromJob) != 0);      // the child belongs to the job of the one that starts it
  if (joined != kSuccess) [[unlikely]] {
    objects->release(created.id);
    if (windows_child) objects->release(thread_object.id);
    return joined;
  }
  if (!windows_child) objects->add_ref(created.id);      // (one reference for each of the two handles)
  token_inherit(parent_pid, spec.pid);      // (the child starts with a copy of the token of its parent)
  status = parent_pid == p.id() ? runtime->spawn_process(spec) : runtime->spawn_process_for(parent_pid, spec);
#ifdef TCOS_TRACE_SERVICE_FAILURES
  {
    // (with the trace of failing services: which program each new process is - a process's failures are said by its id only)
    char head[48] = "process started: ";
    uint32_t at = 17;
    char digits[24];
    uint32_t count = 0;
    for (uint64_t v = spec.pid; v || count == 0; v /= 10) digits[count++] = static_cast<char>('0' + v % 10);
    while (count) head[at++] = digits[--count];
    head[at++] = ' ';
    String line(allocator);
    if (line.assign(StringView(head, at)) && line.append(command_line.view())) process_log(line.view());
  }
#endif
  if (status != kSuccess) [[unlikely]] {
    token_process_exited(spec.pid);
    objects->job_forget(spec.pid);
    objects->release(created.id);
    objects->release(thread_object.id);
    return status;
  }
  uint64_t process_slot = 0, thread_slot = 0;
  const uint32_t first = give_handle(p, *objects, created.id, r.args[0], &process_slot);
  const uint32_t second = give_handle(p, *objects, thread_object.id, r.args[1], &thread_slot);
  if (first != kSuccess || second != kSuccess) {      // (it has been started already: it is stopped again)
    if (first == kSuccess) p.close_descriptor(process_slot);
    if (second == kSuccess) p.close_descriptor(thread_slot);
    runtime->terminate_process(spec.pid, 1);
    return first != kSuccess ? first : second;
  }
  if (pid_out != 0 && !p.write_user_u32(pid_out, uint32_t(spec.pid))) return kAccessViolation;
  if (tid_out != 0 && !p.write_user_u32(tid_out, uint32_t(main_tid))) return kAccessViolation;
  if (own_debugger) {
    const uint32_t attached = debug_attach_new_process(p, debug_object, spec.pid, (flags_arg & kNoDebugInherit) == 0);
    if (attached != kSuccess) [[unlikely]] {      // (the process is not given out: it ends before it ran)
      p.close_descriptor(process_slot);
      p.close_descriptor(thread_slot);
      runtime->terminate_process(spec.pid, attached);
      return attached;
    }
    if ((flags_arg & kCreateSuspended) == 0) runtime->resume_process(spec.pid);
  } else if (debug_child) {
    debug_attach_child(p, spec.pid);
    if ((flags_arg & kCreateSuspended) == 0) runtime->resume_process(spec.pid);
  }
  return kSuccess;
}

namespace {

constexpr uint32_t kInvalidInfoClass = 0xC0000003u, kInfoLengthMismatch = 0xC0000004u, kPortNotSet = 0xC0000353u, kDatatypeMisalignment = 0x80000002u;
constexpr uint64_t kCurrentProcessHandle = ~uint64_t{0};

// The Win32 priority class constants and NT's numbers for them (PROCESS_PRIORITY_CLASS.PriorityClass).
uint32_t nt_priority_class(uint32_t win32) {
  switch (win32) {
    case 0x40: return 1;       // IDLE
    case 0x4000: return 5;     // BELOW_NORMAL
    case 0x8000: return 6;     // ABOVE_NORMAL
    case 0x80: return 3;       // HIGH
    case 0x100: return 4;      // REALTIME
    default: return 2;         // NORMAL
  }
}
uint32_t win32_priority_class(uint32_t nt) {
  switch (nt) {
    case 1: return 0x40;
    case 5: return 0x4000;
    case 6: return 0x8000;
    case 3: return 0x80;
    case 4: return 0x100;
    default: return 0x20;
  }
}

}  // namespace

// The base level of each priority class (the kernel scheduler's absolute priority a THREAD_PRIORITY_NORMAL thread of that class runs at), and how a relative thread
// priority offsets it; at the two extremes (idle, time-critical) real Windows saturates to an absolute level instead of adding an offset, which this keeps.
namespace {
int32_t class_base_level(uint32_t win32_class) {
  switch (win32_class) {
    case 0x40: return 4;          // IDLE_PRIORITY_CLASS
    case 0x4000: return 6;        // BELOW_NORMAL_PRIORITY_CLASS
    case 0x8000: return 10;       // ABOVE_NORMAL_PRIORITY_CLASS
    case 0x80: return 13;         // HIGH_PRIORITY_CLASS
    case 0x100: return 24;        // REALTIME_PRIORITY_CLASS
    default: return 8;            // NORMAL_PRIORITY_CLASS
  }
}
int32_t level_from_base(int32_t base, bool realtime, int32_t relative) {
  if (relative <= -15) return realtime ? 16 : 1;      // THREAD_PRIORITY_IDLE
  if (relative >= 15) return realtime ? 31 : 15;      // THREAD_PRIORITY_TIME_CRITICAL
  int32_t level = base + relative;
  level = level < 1 ? 1 : level;
  level = level > 31 ? 31 : level;
  return level;
}
}  // namespace

int32_t absolute_thread_priority(uint32_t win32_class, int32_t relative) {
  return level_from_base(class_base_level(win32_class), win32_class == 0x100, relative);
}
int32_t process_base_level(const Process& p) { return p.base_priority != 0 ? p.base_priority : class_base_level(p.priority_class); }
int32_t thread_priority_level(const Process& p, int32_t relative) { return level_from_base(process_base_level(p), p.priority_class == 0x100, relative); }

void repriority_threads(Process& p) {
  IProcessRuntime* runtime = p.runtime();
  if (!runtime) return;
  for (uint32_t i = 0; i < Process::kMaxThreads; ++i) {
    Process::ThreadRecord* record = p.thread_at(i);
    if (!record || !record->used || record->finished) continue;
    record->current_priority = 0;      // (a level set directly gives way to the class's)
    runtime->set_priority(record->id, thread_priority_level(p, record->priority));
  }
}

namespace {

// The UNICODE_STRING and its characters (UTF-16 bytes) in the caller's buffer.
uint32_t write_image_name(Process& p, ConstByteView chars, uint64_t buffer, uint32_t length, uint64_t returned) {
  const uint32_t need = uint32_t(16 + chars.size() + 2);
  if (returned != 0 && !p.write_user_u32(returned, need)) return kAccessViolation;
  if (length < need) return kInfoLengthMismatch;
  uint8_t out[16] = {};
  const uint64_t bytes = chars.size(), text_at = buffer + 16;
  out[0] = uint8_t(bytes); out[1] = uint8_t(bytes >> 8);
  out[2] = uint8_t(bytes + 2); out[3] = uint8_t((bytes + 2) >> 8);
  for (uint32_t i = 0; i < 8; ++i) out[8 + i] = uint8_t(text_at >> (8 * i));
  if (!p.write_user(buffer, ConstByteView(out, 16))) return kAccessViolation;
  if (bytes != 0 && !p.write_user(text_at, chars)) return kAccessViolation;
  const uint8_t terminator[2] = {};
  return p.write_user(text_at + bytes, ConstByteView(terminator, 2)) ? kSuccess : kAccessViolation;
}

// The image path of the process as UTF-16 bytes into `chars`: its NT name ("\\Device\\HarddiskVolume1\\...") when `native`, else its Win32 name.
// kSuccess, kInvalidInfoClass when the path of that process is not known, or another NTSTATUS.
uint32_t image_name_chars(Process& p, bool self, uint64_t pid, bool native, ByteBuffer& chars) {
  ByteBuffer win32(p.files().allocator());
  if (self) {
    uint64_t peb = 0, parameters = 0, image_length = 0, image_buffer = 0;
    uint8_t name[16] = {};
    p.read_user_u64(p.gs_base() + 0x60, &peb);
    if (peb == 0 || !p.read_user_u64(peb + 0x20, &parameters) || !p.read_user(parameters + 0x60, ByteView(name, 16))) return kAccessViolation;
    image_length = name[0] | (uint64_t{name[1]} << 8);
    for (uint32_t i = 0; i < 8; ++i) image_buffer |= uint64_t{name[8 + i]} << (8 * i);
    uint8_t text[2 * 520] = {};
    if (image_length > sizeof(text) - 2 || !p.read_user(image_buffer, ByteView(text, image_length))) return kInfoLengthMismatch;
    if (!win32.append(ConstByteView(text, image_length))) return kNoMemory;
  } else {
    char path[520];
    ObjectManager* objects = system_objects();
    const uint32_t size = objects ? objects->process_image_get(pid, path, sizeof(path)) : 0;
    if (size == 0) return kInvalidInfoClass;
    if (!util::append_utf16le(&win32, StringView(path, size))) return kNoMemory;
  }
  chars.clear();
  if (native && win32.size() >= 4 && win32.view()[1] == 0 && win32.view()[2] == ':') {      // "C:" is the volume's device
    if (!util::append_utf16le(&chars, "\\Device\\HarddiskVolume1") || !chars.append(win32.view().subview(4, win32.size() - 4))) return kNoMemory;
    return kSuccess;
  }
  return chars.append(win32.view()) ? kSuccess : kNoMemory;
}

// ProcessImageFileName (the NT name, "\\Device\\HarddiskVolume1\\dir\\program.exe") and ProcessImageFileNameWin32 (the Win32 name): a UNICODE_STRING followed by its characters.
// The path of this process is in its parameters, that of another one was noted when it was started.
uint32_t image_file_name(Process& p, uint64_t buffer, uint32_t length, uint64_t returned, bool self, uint64_t pid, bool native) {
  ByteBuffer chars(p.files().allocator());
  const uint32_t status = image_name_chars(p, self, pid, native, chars);
  if (status != kSuccess) [[unlikely]] return status;
  return write_image_name(p, chars.view(), buffer, length, returned);
}

struct Buffer {
  uint8_t bytes[128] = {};
  void put(uint32_t at, uint64_t value, uint32_t size) { for (uint32_t i = 0; i < size; ++i) bytes[at + i] = uint8_t(value >> (8 * i)); }
};

}  // namespace

uint32_t process_nt_image_name(Process& p, uint64_t pid, ByteBuffer& out) {
  constexpr uint32_t kInvalidCid = 0xC000000Bu;
  out.clear();
  if (pid == 0) [[unlikely]] return kInvalidCid;      // (the idle process has no image, and is no process that can be named)
  if (pid == p.id()) return image_name_chars(p, true, pid, true, out);
  if (pid == 4) return kSuccess;      // System: the kernel itself, no image file (an empty name)
  if (pid == 0x1D4) return util::append_utf16le(&out, "\\Device\\HarddiskVolume1\\Windows\\System32\\services.exe") ? kSuccess : kNoMemory;      // (process_list's services.exe)
  const uint32_t status = image_name_chars(p, false, pid, true, out);
  if (status != kInvalidInfoClass) return status;
  // No path noted: a process that exists still answers (with an empty name), one that does not is an invalid client id.
  IProcessRuntime* runtime = p.runtime();
  IProcessRuntime::ProcessEntry entries[64];
  const uint32_t count = runtime ? runtime->list_processes(entries, 64) : 0;
  for (uint32_t i = 0; i < count; ++i) if (entries[i].pid == pid) return kSuccess;
  return kInvalidCid;
}

uint32_t nt_query_information_process(Process& p, const SyscallRequest& r) {
  uint64_t returned = 0;
  if (!argument(p, r, 4, &returned)) return kAccessViolation;
  const uint32_t info_class = uint32_t(r.args[1]), length = uint32_t(r.args[3]);      // (ULONGs: the upper halves of the arguments are not defined)
  if (info_class == 30) {      // ProcessDebugObjectHandle probes the buffer (a HANDLE, ULONG-aligned) and the ReturnLength pointer before it checks the length
    if (length != 0) {
      if ((r.args[2] & 3) != 0) [[unlikely]] return kDatatypeMisalignment;
      if (!p.user_writable(r.args[2], length)) [[unlikely]] return kAccessViolation;
    }
    if (returned != 0 && !p.user_writable(returned, 4)) [[unlikely]] return kAccessViolation;
    if (length != 8) [[unlikely]] return kInfoLengthMismatch;
  }
  // The fixed-size classes check the length first, then the buffer, then the handle (Windows answers a NULL handle with a wrong length with the
  // length mismatch). Most tell the length they want on a mismatch; ProcessWow64Information does not.
  enum : uint8_t { Exact, AtLeast, Counters };
  struct Shape { uint32_t info_class, size; uint8_t rule; bool tell, probe; };
  static constexpr Shape kShapes[] = {
    {0, 48, Exact, true, true},    {1, 48, Exact, true, false},   {2, 48, Exact, true, true},    {3, 88, Counters, true, true},
    {4, 32, Exact, true, true},    {7, 8, Exact, false, true},     {12, 4, Exact, true, true},    {18, 2, Exact, true, true},
    {20, 4, AtLeast, true, true},  {21, 8, Exact, true, true},    {24, 4, Exact, true, true},    {26, 8, Exact, false, true},
    {31, 4, Exact, true, true},    {34, 4, Exact, true, true},    {36, 4, Exact, true, true},    {37, 64, Exact, true, true},
  };
  {      // a class this does not know is refused before anything else is looked at
    static constexpr uint32_t kKnown[] = {0, 1, 2, 3, 4, 7, 12, 18, 20, 21, 24, 26, 27, 30, 31, 34, 36, 37, 43, 58};
    bool known = false;
    for (uint32_t c : kKnown) known |= c == info_class;
    if (!known) [[unlikely]] return kInvalidInfoClass;
  }
  for (const Shape& shape : kShapes) {
    if (shape.info_class != info_class) continue;
    const bool fits = shape.rule == Exact ? length == shape.size : shape.rule == AtLeast ? length >= shape.size : (length == 88 || length == 96);
    if (!fits) [[unlikely]] {
      if (shape.tell && returned != 0 && !p.write_user_u32(returned, shape.size)) return kAccessViolation;
      return kInfoLengthMismatch;
    }
    if (shape.probe && r.args[2] == 0) [[unlikely]] return kAccessViolation;
    break;
  }
  bool child_exited = false;
  uint32_t child_code = 0;
  uint64_t child_pid = 0;
  bool self = r.args[0] == kCurrentProcessHandle;
  if (!self) {
    if (!process_handle_info(p, r.args[0], &child_exited, &child_code, &child_pid)) return kInvalidHandle;
    self = child_pid == p.id();      // (OpenProcess on the own id gives a handle to this very process)
  }
  if (process_handle_lacks(p, r.args[0], 0x400 | 0x1000)) return 0xC0000022u;      // neither PROCESS_QUERY_INFORMATION nor PROCESS_QUERY_LIMITED_INFORMATION
  // The classes a handle with the limited right only may not ask for: the debugger's things and the cookie.
  if (process_handle_lacks(p, r.args[0], 0x400) && (info_class == 7 || info_class == 30 || info_class == 31 || info_class == 34 || info_class == 36)) return 0xC0000022u;
  if (info_class == 27 || info_class == 43) return image_file_name(p, r.args[2], length, returned, self, child_pid, info_class == 27);
  if (info_class == 58) {      // ProcessHandleTable: the values of the process's open handles, a ULONG each (Chromium's sandbox walks it to close handles before lockdown)
    if (!self) return kNotImplemented;      // (only the own table: the handles of another program are its runtime's)
    uint32_t open = 0;
    for (uint64_t slot = 0; slot < ProcessFiles::kMaxDescriptors; ++slot) if (p.files().kind(slot) != DescriptorKind::Closed) ++open;
    const uint64_t size = uint64_t{open} * 4;
    if (returned != 0 && !p.write_user_u32(returned, uint32_t(size))) return kAccessViolation;
    if (length < size) return kInfoLengthMismatch;
    uint8_t chunk[256];
    uint32_t used = 0;
    uint64_t at = r.args[2];
    for (uint64_t slot = 0; slot < ProcessFiles::kMaxDescriptors; ++slot) {
      if (p.files().kind(slot) == DescriptorKind::Closed) continue;
      const uint32_t handle = uint32_t((slot + 1) * 4);
      for (uint32_t i = 0; i < 4; ++i) chunk[used + i] = uint8_t(handle >> (8 * i));
      used += 4;
      if (used == sizeof(chunk)) {
        if (!p.write_user(at, ConstByteView(chunk, used))) return kAccessViolation;
        at += used;
        used = 0;
      }
    }
    if (used != 0 && !p.write_user(at, ConstByteView(chunk, used))) return kAccessViolation;
    return kSuccess;
  }
  if (info_class == 30) {      // a new handle to the debug object the program is attached to; none (0, STATUS_PORT_NOT_SET) if nobody debugs it
    const uint64_t target = self ? p.id() : child_pid;
    uint64_t handle = 0;
    uint32_t status = kSuccess;
    if (debug_object_of(target) == 0) {
      status = kPortNotSet;
    } else {
      handle = debug_object_handle(p, target);
      if (handle == 0) [[unlikely]] return debug_object_of(target) == 0 ? kPortNotSet : 0xC000009Au;      // (it went meanwhile; or STATUS_INSUFFICIENT_RESOURCES: the handle table is full)
    }
    if (!p.write_user_u64(r.args[2], handle)) [[unlikely]] {
      if (handle != 0) p.close_descriptor(handle / 4 - 1);
      return kAccessViolation;
    }
    if (returned != 0 && !p.write_user_u32(returned, 8)) [[unlikely]] return kAccessViolation;
    return status;
  }
  if (info_class == 31) {      // ProcessDebugFlags: TRUE when a debugger of the program debugs the programs it starts too
    if (!p.write_user_u32(r.args[2], debug_inherits(self ? p.id() : child_pid) ? 1u : 0u)) [[unlikely]] return kAccessViolation;
    if (returned != 0 && !p.write_user_u32(returned, 4)) [[unlikely]] return kAccessViolation;
    return kSuccess;
  }
  if (info_class == 34) {      // ProcessExecuteFlags: data is never executable here (NX). x64 Windows refuses the class for a 64-bit program, whose DEP is always on;
                               // a 32-bit one reads MEM_EXECUTE_OPTION_DISABLE | MEM_EXECUTE_OPTION_PERMANENT
    if (!self || p.arch() != UserArch::X86_32) return kInvalidParameter;      // (only a program's own, as on Windows)
    if (!p.write_user_u32(r.args[2], 0x1u | 0x8u)) [[unlikely]] return kAccessViolation;
    if (returned != 0 && !p.write_user_u32(returned, 4)) [[unlikely]] return kAccessViolation;
    return kSuccess;
  }
  if (!self && child_exited && info_class == 37) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
  if (!self && info_class == 7) {      // ProcessDebugPort of another program: -1 when a debugger is attached
    if (length < 8) return kInfoLengthMismatch;
    uint8_t port[8] = {};
    if (debug_object_of(child_pid)) for (uint8_t& v : port) v = 0xFF;
    if (!p.write_user(r.args[2], ConstByteView(port, 8))) return kAccessViolation;
    if (returned != 0 && !p.write_user_u32(returned, 8)) return kAccessViolation;
    return kSuccess;
  }
  uint64_t remote_peb = 0;
  uint32_t remote_priority = 0x20;      // NORMAL_PRIORITY_CLASS
  uint8_t remote_image[64] = {};
  IProcessRuntime::RemoteOp remote;
  remote.kind = IProcessRuntime::RemoteOp::ProcessInfo;
  bool remote_known = false;
  if (!self && p.runtime() && (info_class == 0 || info_class == 37 || info_class == 18 || info_class == 2 || info_class == 3 || info_class == 4 || info_class == 26)) {      // (another program's PEB and image are not ours to look into: it tells)
    if (p.runtime()->remote_operation(child_pid, remote) == kSuccess) {
      remote_known = true;
      remote_peb = remote.address;
      remote_priority = remote.protect;
      for (uint32_t i = 0; i < 64; ++i) remote_image[i] = remote.image[i];
    }
  }
  Buffer b;
  uint32_t size = 0;
  IProcessRuntime* runtime = p.runtime();
  if (info_class == 0) {      // PROCESS_BASIC_INFORMATION
    uint64_t peb = 0;
    if (self) p.read_user_u64(p.gs_base() + 0x60, &peb);      // (another process's address space is not ours to look into)
    b.put(0, self ? 259 : (child_exited ? child_code : 259u), 8);      // ExitStatus (STILL_ACTIVE)
    b.put(8, self ? peb : remote_peb, 8);                               // PebBaseAddress
    b.put(16, runtime ? runtime->affinity(0) : 1, 8);                   // AffinityMask
    b.put(24, uint32_t(self ? process_base_level(p) : absolute_thread_priority(remote_priority, 0)), 8);      // BasePriority: the level of the priority class (or the one set)
    b.put(32, self ? p.id() : child_pid, 8);                            // UniqueProcessId
    b.put(40, self ? p.parent_id() : p.id(), 8);                        // InheritedFromUniqueProcessId
    size = 48;
  } else if (info_class == 37) {      // ProcessImageInformation: SECTION_IMAGE_INFORMATION
    const uint8_t(&image)[64] = self ? p.image_information() : remote_image;
    for (uint32_t i = 0; i < 64; ++i) b.bytes[i] = image[i];
    size = 64;
  } else if (info_class == 18 && !self) {      // ProcessPriorityClass of another program
    b.put(1, nt_priority_class(remote_priority), 1);
    size = 2;
  } else if (info_class == 26 || info_class == 24) {      // ProcessWow64Information: the 32-bit PEB of a 32-bit process, 0 for a 64-bit one; ProcessSessionInformation: session 1
    if (info_class == 24) {
      b.put(0, 1, 4);
    } else if (self && p.arch() == UserArch::X86_32) {
      uint64_t peb = 0;
      p.read_user_u64(p.gs_base() + 0x60, &peb);      // (the PEB; the 32-bit one is the page after it)
      b.put(0, peb + kWindowsPeb32Offset, 8);
    } else if (!self) {
      if (!remote_known && !child_exited) [[unlikely]] return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING (it went while it was asked)
      b.put(0, remote.wow64_peb, 8);
    }
    size = info_class == 24 ? 4 : 8;
  } else if (info_class == 1) {      // QUOTA_LIMITS: no pool or page-file quota is enforced (~0); the working-set bounds are Windows' defaults for a process
    b.put(0, 2048, 8);               // PagedPoolLimit
    b.put(8, 2048, 8);               // NonPagedPoolLimit
    b.put(16, 204800, 8);            // MinimumWorkingSetSize
    b.put(24, 1413120, 8);           // MaximumWorkingSetSize
    b.put(32, ~uint64_t{0}, 8);      // PagefileLimit
    b.put(40, ~uint64_t{0}, 8);      // TimeLimit
    size = 48;
  } else if (!self && (info_class == 2 || info_class == 3 || info_class == 4)) {      // another program's I/O counters, memory and times
    if (info_class == 3) {
      b.put(0, remote.mapped_bytes, 8);
      b.put(8, remote.mapped_bytes, 8);
      const uint32_t used_at[5] = {24, 32, 72, 80, 88};      // the working set and page file figures: what it uses
      for (uint32_t at : used_at) b.put(at, remote.resident_bytes, 8);
      size = length >= 96 ? 96 : 88;
    } else if (info_class == 4) {
      b.put(0, remote_known ? remote.create_time : 0, 8);
      if (child_exited) b.put(8, remote_known ? remote.create_time : 0, 8);      // ExitTime (an ended program's is not kept: its start)
      b.put(24, remote.cpu_time, 8);
      size = 32;
    } else {      // IO_COUNTERS
      for (uint32_t i = 0; i < 6; ++i) b.put(i * 8, remote.io[i], 8);
      size = 48;
    }
  } else if (!self && info_class == 20) {      // ProcessHandleCount of another program: its runtime counts its open handles (an ended program has none)
    uint64_t open = 0;
    if (!child_exited) {
      if (!runtime) [[unlikely]] return kNotImplemented;
      IProcessRuntime::RemoteOp count;
      count.kind = IProcessRuntime::RemoteOp::Handles;      // (with no room for the records: how many there are)
      const uint32_t counted = runtime->remote_operation(child_pid, count);
      if (counted != kSuccess && counted != 0xC000010Au) [[unlikely]] return counted;
      if (counted == kSuccess) open = count.done;
    }
    b.put(0, open, 4);
    size = 4;
  } else if (!self) {
    return kInvalidInfoClass;
  } else {
    switch (info_class) {
      case 2: {      // IO_COUNTERS: Read/Write/OtherOperationCount, Read/Write/OtherTransferCount
        const Process::IoCounters& io = p.io_counters;
        b.put(0, Process::counted(io.read_operations), 8);
        b.put(8, Process::counted(io.write_operations), 8);
        b.put(16, Process::counted(io.other_operations), 8);
        b.put(24, Process::counted(io.read_bytes), 8);
        b.put(32, Process::counted(io.write_bytes), 8);
        b.put(40, Process::counted(io.other_bytes), 8);
        size = 48;
        break;
      }
      case 3: {      // VM_COUNTERS_EX
        const uint64_t mapped = p.address_space() ? p.address_space()->mapped_bytes() : 0;
        const uint64_t used = p.address_space() ? p.address_space()->resident_bytes() : 0;      // (pages that were never touched take no memory)
        b.put(0, mapped, 8);         // PeakVirtualSize
        b.put(8, mapped, 8);         // VirtualSize
        b.put(24, used, 8);          // PeakWorkingSetSize
        b.put(32, used, 8);          // WorkingSetSize
        b.put(72, used, 8);          // PagefileUsage
        b.put(80, used, 8);          // PeakPagefileUsage
        b.put(88, used, 8);          // PrivateUsage
        size = length >= 96 ? 96 : 88;
        break;
      }
      case 4: {      // KERNEL_USER_TIMES
        uint64_t used = 0;
        if (runtime) runtime->cpu_time(0, &used);
        b.put(0, p.create_time, 8);
        b.put(24, used, 8);          // UserTime (the time is not split into kernel and user)
        size = 32;
        break;
      }
      case 7: b.put(0, debug_object_of(p.id()) ? ~uint64_t{0} : 0, 8); size = 8; break;      // ProcessDebugPort: -1 when a debugger is attached
      case 12: b.put(0, p.error_mode, 4); size = 4; break;
      case 18: b.put(1, nt_priority_class(p.priority_class), 1); size = 2; break;
      case 20: {      // ProcessHandleCount
        uint32_t open = 0;
        for (uint64_t slot = 0; slot < ProcessFiles::kMaxDescriptors; ++slot) if (p.files().kind(slot) != DescriptorKind::Closed) ++open;
        b.put(0, open, 4);
        size = 4;
        break;
      }
      case 21: b.put(0, runtime ? runtime->affinity(0) : 1, 8); size = 8; break;
      case 26: size = 8; break;                                         // ProcessWow64Information: not a 32-bit process
      case 36: b.put(0, uint32_t(p.id() * 2654435761u) | 1u, 4); size = 4; break;      // ProcessCookie
      default: return kInvalidInfoClass;
    }
  }
  if (returned != 0 && !p.write_user_u32(returned, size)) return kAccessViolation;
  if (length < size) return kInfoLengthMismatch;
  return p.write_user(r.args[2], ConstByteView(b.bytes, size)) ? kSuccess : kAccessViolation;
}

// NtOpenProcess(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PCLIENT_ID): a handle to a running program by its process id. It can be waited for and asked about (the exit status);
// TerminateProcess works on the programs this one started.
uint32_t nt_open_process(Process& p, const SyscallRequest& r) {
  uint8_t id[16];
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  if (r.args[2] == 0) [[unlikely]] return kAccessViolation;      // the OBJECT_ATTRIBUTES are read first: there must be some
  uint64_t object_name = 0;
  if (!p.read_user_u64(r.args[2] + 16, &object_name)) [[unlikely]] return kAccessViolation;
  // A process is opened by its CLIENT_ID and never by a name: neither, or both, is STATUS_INVALID_PARAMETER_MIX.
  if ((r.args[3] == 0) == (object_name == 0)) [[unlikely]] return 0xC0000030u;
  if (r.args[3] == 0) [[unlikely]] return 0xC0000030u;
  if (!p.read_user(r.args[3], ByteView(id, 16))) [[unlikely]] return kAccessViolation;
  uint64_t pid = 0;
  for (uint32_t i = 0; i < 8; ++i) pid |= uint64_t{id[i]} << (8 * i);
  // As on Windows, the low two bits of the id are ignored (pid | 3 opens pid), and an id that is 0 or a thread's names no process.
  pid &= ~kClientIdIgnoredBits;
  if (pid == 0 || is_thread_id(pid)) [[unlikely]] { (void)p.write_user_u64(r.args[0], 0); return 0xC000000Bu; }      // STATUS_INVALID_CID (and no handle, as Windows 7 on)
  const bool exists = pid == p.id() || (p.runtime() && p.runtime()->process_exists(pid));
  uint32_t granted = 0;
  if (exists) if (const uint32_t refused = open_with_descriptor(p, 'p', pid, uint32_t(r.args[1]), kProcessMapping, &granted)) return refused;
  const ObjectManager::Created c = objects->open_process(pid, exists);
  if (c.id == 0) { (void)p.write_user_u64(r.args[0], 0); return c.status == 0xC0000034u ? 0xC000000Bu : c.status; }      // STATUS_INVALID_CID
  uint8_t attributes[4] = {};
  if (r.args[2] != 0) p.read_user(r.args[2] + 24, ByteView(attributes, 4));
  uint64_t slot = 0;
  const uint32_t status = give_handle(p, *objects, c.id, r.args[0], &slot);
  if (status == kSuccess) {
    p.files().set_handle_flags(slot, (attributes[0] & 2) != 0, false);
    p.files().set_denied_access(slot, ~granted & 0x1FFFFFu);      // the rights asked for (the generic ones spelled out, and allowed by the descriptor of the process); the handle lacks the others
  }
  return status;
}

// NtGetNextProcess(Process, DesiredAccess, HandleAttributes, Flags, PHANDLE NewProcess): a handle to the process that follows `Process` (the first when it is null) among
// the processes of the system, in the order of their ids (the order they were made); flag 1 walks backwards. A process that cannot be opened with the rights asked for is
// passed over. *NewProcess is 0 whenever the call fails; STATUS_NO_MORE_ENTRIES at the end.
uint32_t nt_get_next_process(Process& p, const SyscallRequest& r) {
  uint64_t flags_arg = 0, out = 0;
  if (!argument(p, r, 3, &flags_arg) || !argument(p, r, 4, &out)) [[unlikely]] return kAccessViolation;
  if (out == 0 || !p.write_user_u64(out, 0)) [[unlikely]] return kAccessViolation;
  const uint32_t flags = uint32_t(flags_arg), desired = uint32_t(r.args[1]), attributes = uint32_t(r.args[2]);
  if (flags & ~1u) [[unlikely]] return kInvalidParameter;
  const bool backwards = (flags & 1) != 0;
  uint64_t after = 0;
  if (r.args[0] != 0) {
    bool exited = false;
    uint32_t code = 0;
    if (r.args[0] == ~uint64_t{0}) after = p.id();
    else if (!process_handle_info(p, r.args[0], &exited, &code, &after)) [[unlikely]] return kInvalidHandle;
  }
  ObjectManager* objects = system_objects();
  IProcessRuntime* runtime = p.runtime();
  if (!objects) [[unlikely]] return kNotImplemented;
  static constexpr uint32_t kMaxListed = 64;
  IProcessRuntime::ProcessEntry entries[kMaxListed];
  uint32_t count = runtime ? runtime->list_processes(entries, kMaxListed) : 0;
  if (count > kMaxListed) count = kMaxListed;
  bool self_listed = false;
  for (uint32_t i = 0; i < count; ++i) self_listed |= entries[i].pid == p.id();
  if (!self_listed && count < kMaxListed) entries[count++].pid = p.id();      // (a runtime that lists nothing still has the caller)
  uint64_t from = after;
  for (;;) {
    const IProcessRuntime::ProcessEntry* best = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t pid = entries[i].pid;
      if (from != 0 && (backwards ? pid >= from : pid <= from)) continue;
      if (!best || (backwards ? pid > best->pid : pid < best->pid)) best = &entries[i];
    }
    if (!best || desired == 0) return 0x8000001Au;      // STATUS_NO_MORE_ENTRIES (asking for no rights opens none)
    from = best->pid;
    uint32_t granted = 0;
    if (open_with_descriptor(p, 'p', best->pid, desired, kProcessMapping, &granted) != kSuccess) continue;      // (one the caller may not open is passed over)
    const ObjectManager::Created c = objects->open_process(best->pid, true);
    if (c.id == 0) continue;      // (it ended meanwhile)
    uint64_t slot = 0;
    const uint32_t status = give_handle(p, *objects, c.id, out, &slot);
    if (status != kSuccess) [[unlikely]] return status;
    p.files().set_handle_flags(slot, (attributes & 2) != 0, false);      // OBJ_INHERIT
    p.files().set_denied_access(slot, ~granted & 0x1FFFFFu);
    return kSuccess;
  }
}

// ProcessAccessToken (9): PROCESS_ACCESS_TOKEN { HANDLE Token; HANDLE Thread } (Thread is not used): the process runs as that primary token from now on.
static uint32_t set_process_access_token(Process& p, const SyscallRequest& r) {
  const bool wide = p.arch() != UserArch::X86_32;      // (a 32-bit program's structure has 32-bit handles: ntdll's WoW64 layer passes it on as it is)
  const uint32_t size = wide ? 16 : 8;
  if (uint32_t(r.args[3]) != size) [[unlikely]] return kInfoLengthMismatch;
  uint8_t in[16] = {};
  if (r.args[2] == 0 || !p.read_user(r.args[2], ByteView(in, size))) [[unlikely]] return kAccessViolation;
  uint64_t token = 0;
  for (uint32_t i = 0; i < size / 2; ++i) token |= uint64_t{in[i]} << (8 * i);
  if (!wide) token = uint64_t(int64_t(int32_t(uint32_t(token))));      // (a 32-bit handle is sign-extended, as WoW64 does)
  uint64_t pid = p.id();
  if (r.args[0] != kCurrentProcessHandle) {
    bool exited = false;
    uint32_t code = 0;
    if (!process_handle_info(p, r.args[0], &exited, &code, &pid)) [[unlikely]] return kInvalidHandle;
    if (process_handle_lacks(p, r.args[0], 0x200)) [[unlikely]] return 0xC0000022u;      // PROCESS_SET_INFORMATION
    if (exited) [[unlikely]] return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
  }
  return assign_process_token(p, pid, token);
}

uint32_t nt_set_information_process(Process& p, const SyscallRequest& r) {
  if (uint32_t(r.args[1]) == 9) return set_process_access_token(p, r);
  if (r.args[0] != kCurrentProcessHandle) {
    bool exited = false;
    uint32_t code = 0;
    uint64_t pid = 0;
    if (!process_handle_info(p, r.args[0], &exited, &code, &pid)) return kInvalidHandle;
    if (pid != p.id() && uint32_t(r.args[1]) == 31) {      // ProcessDebugFlags of another program: whether its debugger debugs the programs it starts too
      uint8_t flag[4] = {};
      if ((r.args[3] & 0xFFFFFFFFu) != 4 || !p.read_user(r.args[2], ByteView(flag, 4))) return kInfoLengthMismatch;
      debug_set_inherit(pid, flag[0] != 0);
      return kSuccess;
    }
    // ProcessInstrumentationCallback of another program (on Windows it needs SeDebugPrivilege): not supported here - the callback lives in that program's
    // Process, which this call cannot reach. An open gap (tests/windows/wine/README.md).
    if (pid != p.id() && uint32_t(r.args[1]) == 40) return 0xC00000BBu;      // STATUS_NOT_SUPPORTED
    if (pid != p.id()) {      // another program: its scheduling settings are accepted, not applied
      if (exited && uint32_t(r.args[1]) == 21) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING (the affinity of a program that ended)
      return uint32_t(r.args[1]) == 21 || uint32_t(r.args[1]) == 18 || uint32_t(r.args[1]) == 12 ? kSuccess : kInvalidInfoClass;
    }
  }
  const uint32_t info_class = uint32_t(r.args[1]), length = uint32_t(r.args[3]);
  uint8_t in[8] = {};
  switch (info_class) {
    case 12:      // ProcessDefaultHardErrorMode
      if (length != 4 || !p.read_user(r.args[2], ByteView(in, 4))) return length != 4 ? kInfoLengthMismatch : kAccessViolation;
      p.error_mode = in[0] | (uint32_t{in[1]} << 8) | (uint32_t{in[2]} << 16) | (uint32_t{in[3]} << 24);
      return kSuccess;
    case 18:      // ProcessPriorityClass { Foreground, PriorityClass }
      if (length != 2 || !p.read_user(r.args[2], ByteView(in, 2))) return length != 2 ? kInfoLengthMismatch : kAccessViolation;
      if (in[1] < 1 || in[1] > 6) return kInvalidParameter;
      p.priority_class = win32_priority_class(in[1]);
      p.base_priority = 0;      // (the class's level again)
      repriority_threads(p);
      return kSuccess;
    case 31: {    // ProcessDebugFlags of the program itself
      if (length != 4) [[unlikely]] return kInfoLengthMismatch;
      if (!p.read_user(r.args[2], ByteView(in, 4))) [[unlikely]] return kAccessViolation;
      debug_set_inherit(p.id(), (in[0] | in[1] | in[2] | in[3]) != 0);
      return kSuccess;
    }
    case 5: {     // ProcessBasePriority: a base level (KPRIORITY 1 .. 31) for the process's threads; raising it needs SeIncreaseBasePriorityPrivilege, which a program
                  // does not hold
      if (length != 4) [[unlikely]] return kInfoLengthMismatch;
      if (!p.read_user(r.args[2], ByteView(in, 4))) [[unlikely]] return kAccessViolation;
      const int32_t level = int32_t(in[0] | (uint32_t{in[1]} << 8) | (uint32_t{in[2]} << 16) | (uint32_t{in[3]} << 24));
      if (level < 1 || level > 31) [[unlikely]] return kInvalidParameter;
      if (level > process_base_level(p)) [[unlikely]] return 0xC0000061u;      // STATUS_PRIVILEGE_NOT_HELD
      p.base_priority = level;
      repriority_threads(p);
      return kSuccess;
    }
    case 41: {    // ProcessThreadStackAllocation: reserves a stack and gives back its base. PROCESS_STACK_ALLOCATION_INFORMATION { ReserveSize, ZeroBits, StackBase },
                  // or the _EX form, which puts PreferredNode and three reserved ULONGs (zero) before it
      if (length != 24 && length != 40) [[unlikely]] return kInfoLengthMismatch;
      uint8_t raw[40] = {};
      if (!p.read_user(r.args[2], ByteView(raw, length))) [[unlikely]] return kAccessViolation;
      const uint32_t at = length == 40 ? 16 : 0;
      if (length == 40) {
        uint32_t node = 0, reserved = 0;
        for (uint32_t i = 0; i < 4; ++i) { node |= uint32_t{raw[i]} << (8 * i); reserved |= raw[4 + i] | raw[8 + i] | raw[12 + i]; }
        if (reserved != 0 || (node != 0 && node != 0xFFFFFFFFu)) [[unlikely]] return kInvalidParameter;      // (one NUMA node, 0; NUMA_NO_PREFERRED_NODE)
      }
      uint64_t reserve = 0, zero_bits = 0;
      for (uint32_t i = 0; i < 8; ++i) { reserve |= uint64_t{raw[at + i]} << (8 * i); zero_bits |= uint64_t{raw[at + 8 + i]} << (8 * i); }
      if (reserve == 0) [[unlikely]] return kInvalidParameter;
      uint64_t base = 0;
      const uint32_t status = reserve_user_memory(p, reserve, zero_bits, &base);
      if (status != kSuccess) [[unlikely]] return status;
      if (!p.write_user_u64(r.args[2] + at + 16, base)) [[unlikely]] {
        free_user_memory(p, base);
        return kAccessViolation;
      }
      return kSuccess;
    }
    case 34:      // ProcessExecuteFlags: DEP cannot be turned off (x64 Windows refuses the class for a 64-bit program; a 32-bit one's is permanent)
      if (p.arch() != UserArch::X86_32) return kInvalidParameter;
      if (length != 4) [[unlikely]] return kInfoLengthMismatch;
      return 0xC0000022u;      // STATUS_ACCESS_DENIED: MEM_EXECUTE_OPTION_PERMANENT
    case 40: {    // ProcessInstrumentationCallback: PROCESS_INSTRUMENTATION_CALLBACK_INFORMATION { ULONG Version, Reserved; PVOID Callback }, or the bare callback (the
                  // older form). The kernel then sends every thread back to user mode through it (see instrument_user_entry in Kernel/UserMode.cpp); NULL ends it.
      if (p.arch() != UserArch::X86_64) return 0xC00000BBu;      // STATUS_NOT_SUPPORTED: a 32-bit program's way back goes through no 64-bit code here
      if (length != 8 && length != 16) [[unlikely]] return kInfoLengthMismatch;
      uint64_t callback = 0;
      if (!p.read_user_u64(r.args[2] + (length == 16 ? 8 : 0), &callback)) [[unlikely]] return kAccessViolation;
      p.set_instrumentation_callback(callback);
      return kSuccess;
    }
    case 21: {    // ProcessAffinityMask
      if (length != 8 || !p.read_user(r.args[2], ByteView(in, 8))) return length != 8 ? kInfoLengthMismatch : kAccessViolation;
      uint64_t mask = 0;
      for (uint32_t i = 0; i < 8; ++i) mask |= uint64_t{in[i]} << (8 * i);
      return p.runtime() && p.runtime()->set_affinity(0, mask) ? kSuccess : kInvalidParameter;
    }
    default: return kInvalidInfoClass;
  }
}

}  // namespace process::windowsabi
