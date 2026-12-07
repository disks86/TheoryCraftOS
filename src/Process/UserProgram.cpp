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
#include "Process/UserProgram.hpp"
#include "Process/LinuxProcess.hpp"
#include "Process/LinuxVdso.hpp"
#include "Executable/ElfFile.hpp"
#include "Executable/ExecutableKind.hpp"
#include "Executable/PeFile.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Process/ProcessFiles.hpp"
#include "Process/WindowsStartup.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace process {

namespace {
// The arguments as a Windows command line: joined by spaces, an argument with a space in quotes.
bool join_command_line(ArrayView<const StringView> arguments, String* out) {
  bool first = true;
  for (const StringView& argument : arguments) {
    const bool quote = argument.find(' ') != StringView::npos;
    if (!first && !out->append(" ")) [[unlikely]] return false;
    if ((quote && !out->append("\"")) || !out->append(argument) || (quote && !out->append("\""))) [[unlikely]] return false;
    first = false;
  }
  return true;
}
}  // namespace

namespace {
// The library file LoadLibrary found (under its name), then the usual places.
class SingleFileProvider final : public ILibraryProvider {
 public:
  // `path`: where `file` is in the OS file system. The library LoadLibrary asked for is that file; what it imports comes from `fallback`. (A 32-bit program's
  // LoadLibrary: the file it found is the library, and what that imports are 32-bit libraries.)
  SingleFileProvider(StringView name, ConstByteView file, StringView path, ILibraryProvider* fallback) : name_(name), file_(file), path_(path), fallback_(fallback) {}
  bool find(StringView canonical_name, ConstByteView* image) override {
    if (canonical_name.equals(name_) && !used_) { *image = file_; return true; }
    return fallback_ && fallback_->find(canonical_name, image);
  }
  bool find_32bit(StringView canonical_name, ConstByteView* image) override {
    if (canonical_name.equals(name_) && !used_) { *image = file_; return true; }
    return fallback_ && fallback_->find_32bit(canonical_name, image);
  }
  // (only the first time: the library itself is located first, and an import of its own name by a library it brings is looked for as any other)
  bool locate(StringView canonical_name, bool wow, LibrarySearch where, ConstByteView* image, String* os_path) override {
    if (canonical_name.equals(name_) && !used_ && where == LibrarySearch::Normal) {
      used_ = true;
      *image = file_;
      return os_path->assign(path_);
    }
    return fallback_ && fallback_->locate(canonical_name, wow, where, image, os_path);
  }
  bool has_own_copy(StringView file_name, bool wow) override { return fallback_ && fallback_->has_own_copy(file_name, wow); }

 private:
  StringView name_;
  ConstByteView file_;
  StringView path_;
  ILibraryProvider* fallback_;
  bool used_ = false;
};
}  // namespace

namespace {

uint64_t read_u64(AddressSpace& space, uint64_t address, bool* ok) {
  uint8_t raw[8] = {};
  if (!space.read_privileged(address, ByteView(raw, 8))) { *ok = false; return 0; }
  uint64_t v = 0;
  for (uint32_t i = 0; i < 8; ++i) v |= uint64_t{raw[i]} << (8 * i);
  return v;
}
bool write_u64(AddressSpace& space, uint64_t address, uint64_t v) {
  uint8_t raw[8];
  for (uint32_t i = 0; i < 8; ++i) raw[i] = uint8_t(v >> (8 * i));
  return space.write_privileged(address, ConstByteView(raw, 8));
}

// The thread-local data a library brought in has: a slot in every thread's array and a block for every thread that exists (threads made later get theirs from the process's
// templates). False (nothing changed) if there is no room.
bool give_tls(AddressSpace& space, Process& process, Module& module) {
  uint32_t rva = 0, size = 0;
  if (!module.pe->directory(9, &rva, &size) || size < 0x28) return true;
  bool ok = true;
  const uint64_t directory = module.base + rva;
  const uint64_t start = read_u64(space, directory, &ok), end = read_u64(space, directory + 8, &ok), index_at = read_u64(space, directory + 0x10, &ok);
  uint64_t zero_fill = read_u64(space, directory + 0x20, &ok) & 0xFFFFFFFFu;
  if (!ok) return false;
  if (end <= start && zero_fill == 0) return true;      // (only callbacks)
  const uint64_t bytes = end - start;
  Process::ThreadSupport& support = process.thread_support_mutable();
  uint32_t index = 0;
  while (index < kMaxTlsModules && support.tls_taken[index]) ++index;      // (the lowest free slot)
  if (index >= kMaxTlsModules || bytes > (1u << 20) || zero_fill > (1u << 20)) return false;
  uint64_t block_size = 0;
  if (!AddressSpace::round_up(bytes + zero_fill, &block_size)) return false;
  // a block for every thread
  uint32_t done = 0;
  bool failed = false;
  for (uint32_t t = 0; t < Process::kMaxThreads && !failed; ++t) {
    Process::ThreadRecord* thread = process.thread_at(t);
    if (!thread->used || thread->finished || thread->teb == 0) continue;
    uint64_t array = read_u64(space, thread->teb + 0x58, &ok), at = 0;
    if (ok && array == 0) array = read_u64(space, thread->teb + 0x1788, &ok);      // (a thread that has not started: see write_tls)
    if (!ok || array == 0 || !space.find_free(block_size, 0x00007FF000000000ull, &at) || !space.map(at, block_size, kProtRead | kProtWrite)) { failed = true; break; }
    uint8_t chunk[256];
    for (uint64_t copied = 0; copied < bytes && !failed;) {
      const uint64_t k = bytes - copied < sizeof(chunk) ? bytes - copied : sizeof(chunk);
      if (!space.read_privileged(start + copied, ByteView(chunk, k)) || !space.write_privileged(at + copied, ConstByteView(chunk, k))) failed = true;
      copied += k;
    }
    if (failed || !write_u64(space, array + 8 * uint64_t{index}, at)) { space.unmap(at, block_size); failed = true; break; }
    thread->extra_tls[index] = at;
    thread->extra_tls_size[index] = block_size;
    ++done;
  }
  if (!failed) {
    uint8_t raw[4] = {uint8_t(index), uint8_t(index >> 8), uint8_t(index >> 16), uint8_t(index >> 24)};
    if (index_at != 0 && !space.write_privileged(index_at, ConstByteView(raw, 4))) failed = true;
  }
  if (failed) {
    for (uint32_t t = 0; t < Process::kMaxThreads; ++t) {
      Process::ThreadRecord* thread = process.thread_at(t);
      if (thread->extra_tls[index] != 0) { space.unmap(thread->extra_tls[index], thread->extra_tls_size[index]); thread->extra_tls[index] = 0; }
    }
    return false;
  }
  support.tls[index] = TlsTemplate{start, bytes, zero_fill};
  support.tls_taken[index] = true;
  if (index + 1 > support.tls_count) support.tls_count = index + 1;
  module.tls_index = static_cast<int32_t>(index);
  (void)done;
  return true;
}

// The library goes: its blocks are freed, and threads made from now on get an empty one in its slot.
void take_tls(AddressSpace& space, Process& process, const Module& module) {
  if (module.tls_index < 0) return;
  const uint32_t index = static_cast<uint32_t>(module.tls_index);
  for (uint32_t t = 0; t < Process::kMaxThreads; ++t) {
    Process::ThreadRecord* thread = process.thread_at(t);
    if (thread->extra_tls[index] == 0) continue;
    space.unmap(thread->extra_tls[index], thread->extra_tls_size[index]);
    thread->extra_tls[index] = 0;
    thread->extra_tls_size[index] = 0;
  }
  process.thread_support_mutable().tls[index] = TlsTemplate{};
  process.thread_support_mutable().tls_taken[index] = false;
}

}  // namespace

uint32_t UserProgram::load_module(ConstByteView file, StringView canonical_name, StringView os_path, LoadedModule* out, uint32_t capacity, uint32_t* count, bool bind) {
  constexpr uint32_t kNoMemory = 0xC0000017u, kDllNotFound = 0xC0000135u, kBadImage = 0xC000007Bu, kNotSupported = 0xC00000BBu, kBufferTooSmall = 0xC0000023u, kInvalidParameter = 0xC000000Du;
  *count = 0;
  if (!modules_ || !process_) return kNotSupported;
  if (modules_->find_file(os_path)) return kInvalidParameter;      // (the caller looks first: that file is a library already)
  const uint64_t first = modules_->count(), init_first = modules_->init_count();
  SingleFileProvider provider(canonical_name, file, os_path, libraries_);
  String detail(allocator_);
  switch (load_additional_library(space_, allocator_, provider, modules_.get(), canonical_name, &detail, bind)) {
    case LoadStatus::Ok: break;
    case LoadStatus::OutOfMemory: process_log(detail.view()); process_log(canonical_name); return kNoMemory;
    // (said on the log: a program that gives up after this says nothing about why)
    case LoadStatus::Unsupported: process_log("library not loaded (not one for this kind of program): "); process_log(canonical_name); process_log(detail.view()); return kNotSupported;
    case LoadStatus::Malformed: process_log("library not loaded (not a well-formed image): "); process_log(canonical_name); return kBadImage;
    default: process_log("library not loaded (a library it needs is missing): "); process_log(canonical_name); process_log(detail.view()); return kDllNotFound;
  }
  const uint64_t fresh = modules_->init_count() - init_first;
  if (fresh > capacity) {
    modules_->drop_from(space_, first);
    return kBufferTooSmall;
  }
  for (uint64_t i = first; i < modules_->count(); ++i) {      // thread-local data of their own
    if (modules_->modules_[i]->no_bind) continue;
    if (!give_tls(space_, *process_, *modules_->modules_[i])) {
      for (uint64_t k = first; k < i; ++k) take_tls(space_, *process_, *modules_->modules_[k]);
      modules_->drop_from(space_, first);
      return kNotSupported;
    }
  }
  for (uint64_t i = 0; i < fresh; ++i) {
    const Module& m = modules_->init_at(init_first + i);
    LoadedModule& o = out[i];
    o = LoadedModule();
    o.base = m.base;
    o.size = m.size;
    o.entry = m.entry == m.base ? 0 : m.entry;
    for (uint64_t k = 0; k + 1 < sizeof(o.name) && k < m.name.size(); ++k) o.name[k] = m.name.view()[k];
    o.private_layer = m.private_layer;
    if (m.directory.size() < sizeof(o.directory)) for (uint64_t k = 0; k < m.directory.size(); ++k) o.directory[k] = m.directory.view()[k];      // (a longer one is left out: System32 is said)
  }
  *count = static_cast<uint32_t>(fresh);
  return 0;
}

void UserProgram::finish_loading() {
  if (!loading_pending_ || !modules_) return;
  loading_pending_ = false;
  if (program_headers_) bind_program_imports(space_, allocator_, *program_headers_, modules_.get());
  program_headers_.reset();
  write_u64(space_, peb_ + 0x18, ldr_);      // PEB.Ldr
}

bool UserProgram::set_standard_handles(const uint64_t handles[3]) {
  if (!process_ || process_->abi() != SyscallAbi::Windows) return false;
  bool ok = true;
  const uint64_t peb = read_u64(space_, process_->gs_base() + 0x60, &ok);
  const uint64_t parameters = ok ? read_u64(space_, peb + 0x20, &ok) : 0;
  if (!ok || parameters == 0) return false;
  for (uint32_t i = 0; i < 3; ++i) {
    if (!write_u64(space_, parameters + 0x20 + 8 * i, handles[i])) [[unlikely]] return false;
  }
  if (space_.is_32bit()) {      // a 32-bit program's own parameters (the 32-bit PEB's, RTL_USER_PROCESS_PARAMETERS32: the handles at 0x18) say the same
    uint8_t raw[4] = {};
    if (!space_.read_privileged(peb + kWindowsPeb32Offset + 0x10, ByteView(raw, 4))) [[unlikely]] return false;
    const uint64_t parameters32 = raw[0] | (uint64_t{raw[1]} << 8) | (uint64_t{raw[2]} << 16) | (uint64_t{raw[3]} << 24);
    if (parameters32 == 0) [[unlikely]] return false;
    for (uint32_t i = 0; i < 3; ++i) {
      const uint8_t value[4] = {uint8_t(handles[i]), uint8_t(handles[i] >> 8), uint8_t(handles[i] >> 16), uint8_t(handles[i] >> 24)};
      if (!space_.write_privileged(parameters32 + 0x18 + 4 * i, ConstByteView(value, 4))) [[unlikely]] return false;
    }
  }
  return true;
}

bool UserProgram::module_name_at(uint64_t address, char (&name)[40]) const {
  if (!modules_) return false;
  for (uint64_t i = 0; i < modules_->count(); ++i) {
    const Module& m = modules_->at(i);
    if (address < m.base || address - m.base >= m.size) continue;
    uint32_t n = 0;
    for (; n < 39 && n < m.name.size(); ++n) { const char c = m.name.view()[n]; name[n] = c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
    name[n] = 0;
    return true;
  }
  return false;
}

bool UserProgram::module_file_at(uint64_t address, String* out) const {
  if (!modules_) return false;
  for (uint64_t i = 0; i < modules_->count(); ++i) {
    const Module& m = modules_->at(i);
    if (address < m.base || address - m.base >= m.size) continue;
    return !m.file.empty() && out->assign(m.file.view());
  }
  return false;
}

bool UserProgram::reference_module(StringView canonical_name, uint64_t* base) { return modules_ && reference_library(modules_.get(), canonical_name, base); }
bool UserProgram::reference_module_file(StringView os_path, uint64_t* base) { return modules_ && reference_library_file(modules_.get(), os_path, base); }
bool UserProgram::reference_module_base(uint64_t base) { return modules_ && reference_library_base(modules_.get(), base); }

uint32_t UserProgram::release_module(uint64_t base, LoadedModule* out, uint32_t capacity, uint32_t* count) {
  *count = 0;
  if (!modules_) return 0xC00000BBu;
  List<Module*> doomed(allocator_);
  if (!release_library(modules_.get(), allocator_, base, &doomed)) return 0xC0000008u;
  uint32_t n = 0;
  for (Module* m : doomed.view()) {
    if (n >= capacity) break;      // (more than the caller has room for stays marked; the caller asks for few at a time)
    LoadedModule& o = out[n++];
    o = LoadedModule();
    o.base = m->base;
    o.size = m->size;
    o.entry = m->entry == m->base ? 0 : m->entry;
    for (uint64_t k = 0; k + 1 < sizeof(o.name) && k < m->name.size(); ++k) o.name[k] = m->name.view()[k];
  }
  *count = n;
  return 0;
}

uint32_t UserProgram::link_modules(uint64_t from, uint64_t to) {
  if (!modules_) return 0xC00000BBu;
  return link_libraries(modules_.get(), from, to) ? 0 : 0xC0000008u;
}

uint32_t UserProgram::unload_module(uint64_t base) {
  if (!modules_) return 0xC00000BBu;
  if (Module* m = modules_->find_base(base); m && process_) take_tls(space_, *process_, *m);
  return unload_library(space_, modules_.get(), base) ? 0 : 0xC0000008u;
}

namespace {

constexpr uint64_t kMaxInterpreterBytes = 64ull << 20;

// The bytes of a file of the Linux tree by the path a Linux program would use ("/lib64/ld-linux-x86-64.so.2"), following symbolic links on the way and at
// the end (distributions make the interpreter's path a link). False if it is not there, is too big, or the links go round.
bool read_linux_file(allocators::IAllocator& allocator, filesystem::IFileSystem& fs, StringView linux_path, ByteBuffer* out) {
  UniquePointer<ProcessFiles> view = UniquePointer<ProcessFiles>::make(allocator, PathStyle::Posix);
  if (!view) return false;
  const StringView root(filesystem::layout::kLinux);
  view->attach(allocator, fs, root);
  String wanted(allocator), canonical(allocator), host(allocator), target(allocator);
  if (!wanted.assign(linux_path)) return false;
  for (uint32_t hop = 0;; ++hop) {
    if (hop > 8 || !view->canonical_path(wanted.view(), &canonical)) return false;
    if (!host.assign(root) || !host.append(canonical.view())) return false;
    bool to_directory = false;
    target.clear();
    if (fs.read_symbolic_link(host.view(), &target, &to_directory) != filesystem::Status::Ok || target.empty()) break;
    if (target[0] == '/') {      // (a link's target is kept as a path of the file system underneath; one made outside the OS may be the Linux spelling)
      const StringView t = target.view();
      const bool hosted = t.size() >= root.size() && t.first(root.size()) == root && (t.size() == root.size() || t[root.size()] == '/');
      if (!wanted.assign(hosted ? t.without_prefix(root.size()) : t)) return false;
    } else {
      const uint64_t slash = canonical.view().rfind('/');
      if (!wanted.assign(canonical.view().first(slash == StringView::npos ? 0 : slash)) || !wanted.push_back('/') || !wanted.append(target.view())) return false;
    }
  }
  UniquePointer<filesystem::IFile> file;
  if (fs.open_file(host.view(), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) return false;
  const uint64_t size = file->size();
  if (size == 0 || size > kMaxInterpreterBytes || !out->put_zeros(size)) return false;
  uint64_t done = 0;
  while (done < size) {
    uint64_t got = 0;
    if (file->read(done, out->writable_view().subview(done, size - done), &got) != filesystem::Status::Ok || got == 0) return false;
    done += got;
  }
  return true;
}

}  // namespace

LoadStatus UserProgram::load(ConstByteView file, ArrayView<const StringView> arguments, ArrayView<const StringView> environment, ConstByteView random) {
  if (process_) [[unlikely]] return LoadStatus::Malformed;      // already loaded
  const exe::ExecutableKind kind = exe::identify_executable(file.at_most(exe::kIdentifyBytes));
  ProcessBinding binding;
  LoadedImage image;
  uint64_t stack_top = 0, stack_pointer = 0, heap_start = 0, fs_base = 0, gs_base = 0, argument = 0, argument2 = 0, dispatcher = 0, thread_thunk = 0, thread_teb = 0;
  uint64_t thread_initializer = 0, ntdll_base = 0, apc_dispatcher = 0, callback_dispatcher = 0;
  Process::ThreadSupport thread_support;
  uint8_t image_information[64] = {};
  UniquePointer<ModuleSet> loaded_modules;      // (kept by the program once everything worked)
  const StringView path = arguments.empty() ? StringView("") : arguments[0];
  if (kind == exe::ExecutableKind::Elf) {
    exe::ElfFile elf(allocator_);
    if (!elf.parse(file)) [[unlikely]] return LoadStatus::Malformed;
    if (!bind_executable(elf, &binding)) [[unlikely]] return LoadStatus::Unsupported;
    LoadStatus status = LoadStatus::Ok;
    if (elf.interpreter().empty()) {
      status = load_elf(elf, file, space_, &image);
    } else {      // dynamically linked: its interpreter (ld.so) from the Linux tree does the linking
      ByteBuffer interpreter_file(allocator_);
      exe::ElfFile interpreter(allocator_);
      if (!files_ || !read_linux_file(allocator_, *files_, elf.interpreter(), &interpreter_file)) {
        detail_.assign(StringView("the interpreter "));
        detail_.append(elf.interpreter());
        detail_.append(StringView(" was not found"));
        return LoadStatus::NeedsLibraries;
      }
      if (!interpreter.parse(interpreter_file.view())) [[unlikely]] return LoadStatus::Malformed;
      status = load_dynamic_elf(elf, file, interpreter, interpreter_file.view(), space_, &image);
    }
    if (status == LoadStatus::Ok) status = map_stack(space_, kDefaultStackBytes, &stack_top);
    // The vDSO (x86-64): clock reads without a system call. A program runs without it too (its C library then makes the calls), so no room is no failure.
    if (status == LoadStatus::Ok && map_linux_vdso(space_, binding.arch, host_, &image.vdso_base) != LoadStatus::Ok) image.vdso_base = 0;
    if (status == LoadStatus::Ok) status = build_linux_stack(space_, stack_top, image, arguments, environment, path, random, &stack_pointer,
                                                                       binding.arch == UserArch::AArch64 ? StringView("aarch64") : binding.arch == UserArch::RiscV64 ? StringView("riscv64") : binding.arch == UserArch::LoongArch64 ? StringView("loongarch64") : StringView("x86_64"));
    if (status != LoadStatus::Ok) [[unlikely]] return status;
    if (!AddressSpace::round_up(image.end, &heap_start)) [[unlikely]] return LoadStatus::Malformed;
  } else if (kind == exe::ExecutableKind::Pe) {
    UniquePointer<exe::PeFile> headers = UniquePointer<exe::PeFile>::make(allocator_, allocator_);
    if (!headers) [[unlikely]] return LoadStatus::OutOfMemory;
    exe::PeFile& pe = *headers;
    if (!pe.parse(file)) [[unlikely]] return LoadStatus::Malformed;
    if (!bind_executable(pe, &binding)) [[unlikely]] return LoadStatus::Unsupported;
    const bool wow = binding.arch == UserArch::X86_32;      // a 32-bit program: everything it can point at is below 2 GiB
    if (wow) space_.set_top(AddressSpace::kUserTop32);
    describe_pe_image(pe, file.size(), image_information);
    if (!pe.imports().empty() && !libraries_) return LoadStatus::NeedsLibraries;      // nothing resolves imports: it would jump to address 0
    LoadStatus status = load_pe(pe, file, space_, &image, false);
    if (status != LoadStatus::Ok) [[unlikely]] return status;
    describe_image_pages(space_, pe, image.base);      // (the pages are an image, committed, whatever their access)
    const StringView program_file = path.empty() ? StringView("program.exe") : path.substr(path.rfind('\\') == StringView::npos ? 0 : path.rfind('\\') + 1);
    // The stack first: it has a fixed place below the top, which a 32-bit program's moved libraries (placed from the top down) must leave free.
    const uint64_t stack_bytes = wow ? kDefaultStackBytes32 : kDefaultStackBytes;
    status = map_stack(space_, stack_bytes, &stack_top, true);
    if (status != LoadStatus::Ok) [[unlikely]] return status;
    UniquePointer<ModuleSet> modules;
    if (libraries_) {
      modules = UniquePointer<ModuleSet>::make(allocator_, allocator_);
      if (!modules) [[unlikely]] return LoadStatus::OutOfMemory;
      status = load_windows_modules(space_, allocator_, pe, file, program_file, *libraries_, modules.get(), &detail_, !defer_loading_);
      if (status != LoadStatus::Ok) [[unlikely]] return status;
    }
    stack_pointer = windows_initial_stack_pointer(stack_top);
    String command_line(allocator_);
    if (!command_line_.empty() ? !command_line.assign(command_line_.view()) : !join_command_line(arguments, &command_line)) [[unlikely]] return LoadStatus::OutOfMemory;
    WindowsStartupInput input;
    input.allocator = &allocator_;
    input.process_id = id_;
    input.thread_id = windows_main_thread_id(id_);
    input.stack_top = stack_top;
    input.stack_size = stack_bytes;
    input.image_path = path.empty() ? StringView("C:\\program.exe") : path;
    input.command_line = command_line.view();
    input.environment = environment;
    input.processor_count = processor_count_;
    if (has_startup_) input.startup = &startup_;
    input.defer_ldr = defer_loading_ && modules;
    input.current_directory = working_directory_.empty() ? StringView("/") : working_directory_.view();
    // The module lists for PEB.Ldr: the program, then the libraries in load order; the initialization order as indexes.
    List<WindowsModule> listed(allocator_);
    List<uint32_t> init_order(allocator_);
    if (modules) {
      for (uint64_t i = 0; i < modules->count(); ++i) {
        const Module& m = modules->at(i);
        WindowsModule entry{m.main ? program_file : m.name.view(), m.base, m.size, m.entry, m.main, true};
        entry.directory = m.directory.view();
        entry.private_layer = m.private_layer;
        (m.main ? &pe : m.pe)->directory(9, &entry.tls_rva, &entry.tls_size);      // IMAGE_DIRECTORY_ENTRY_TLS (the program's headers are the caller's)
        if (!listed.push_back(entry)) [[unlikely]] return LoadStatus::OutOfMemory;
      }
      for (uint64_t i = 0; i < modules->init_count(); ++i) {
        for (uint32_t j = 0; j < listed.count(); ++j) {
          if (&modules->at(j) == &modules->init_at(i) && !init_order.push_back(j)) [[unlikely]] return LoadStatus::OutOfMemory;
        }
      }
      input.modules = listed.view();
      input.init_order = init_order.view();
    }
    WindowsStartup startup;
    status = build_windows_startup(space_, pe, image, input, &startup);
    if (status != LoadStatus::Ok) [[unlikely]] return status;
    gs_base = startup.teb;
    if (wow) fs_base = startup.teb + kWindowsTeb32Offset;      // (the TEB a 32-bit program sees)
    argument = startup.peb;
    // With ntdll the thread starts in RtlUserThreadStart(entry, parameter), which runs the libraries' entry points and then the program's.
    const uint64_t thunk = modules ? modules->export_address("ntdll.dll", "RtlUserThreadStart") : 0;
    if (thunk != 0) {
      argument = image.entry;
      argument2 = startup.peb;
      image.entry = thunk;
    }
    // A 32-bit program finds its two arguments on its stack, as a call leaves them.
    if (wow && !windows_initial_stack_32(space_, stack_top, static_cast<uint32_t>(argument), static_cast<uint32_t>(argument2), &stack_pointer)) [[unlikely]] return LoadStatus::OutOfMemory;
    dispatcher = modules ? modules->export_address("ntdll.dll", "KiUserExceptionDispatcher") : 0;
    thread_thunk = modules ? modules->export_address("ntdll.dll", "TcosThreadStart") : 0;
    // Every thread enters user mode at ntdll's LdrInitializeThunk(CONTEXT of its start, ntdll's base), as on Windows (see enter_thread_initializer in
    // Kernel/UserMode.cpp; a 32-bit program's is the 32-bit ntdll's), and runs user APCs in its KiUserApcDispatcher.
    thread_initializer = modules ? modules->export_address("ntdll.dll", "LdrInitializeThunk") : 0;
    apc_dispatcher = modules ? modules->export_address("ntdll.dll", "KiUserApcDispatcher") : 0;
    callback_dispatcher = modules ? modules->export_address("ntdll.dll", "KiUserCallbackDispatcher") : 0;      // (win32k's calls into user32.dll)
    for (uint64_t i = 0; thread_initializer != 0 && i < modules->count(); ++i) {
      const Module& m = modules->at(i);
      if (thread_initializer >= m.base && thread_initializer - m.base < m.size) ntdll_base = m.base;
    }
    if (ntdll_base == 0) thread_initializer = 0;
    thread_support.peb = startup.peb;
    for (uint32_t i = 0; i < startup.tls_count; ++i) thread_support.tls[i] = startup.tls[i];
    thread_support.tls_count = startup.tls_count;
    for (uint32_t i = 0; i < startup.tls_count; ++i) thread_support.tls_taken[i] = true;
    thread_support.start_thunk = thread_thunk;
    thread_teb = startup.teb;
    loaded_modules = static_cast<UniquePointer<ModuleSet>&&>(modules);
    if (defer_loading_ && loaded_modules) {      // what a first thread has to do before it runs
      peb_ = startup.peb;
      ldr_ = startup.ldr;
      loading_pending_ = true;
      program_headers_ = static_cast<UniquePointer<exe::PeFile>&&>(headers);
    }
  } else {
    return LoadStatus::NotExecutable;
  }
  UniquePointer<Process> process = UniquePointer<Process>::make(allocator_, id_, binding, space_, host_);
  if (!process) [[unlikely]] return LoadStatus::OutOfMemory;
  process->set_image_information(image_information);
  process->create_time = host_.realtime_ns() / 100 + 11644473600ull * 10000000ull;      // (FILETIME)
  process->attach_address_space(space_, heap_start);
  process->set_initial_thread_pointers(fs_base, gs_base);
  process->set_exception_dispatcher(dispatcher);
  process->set_thread_initializer(thread_initializer, ntdll_base);
  process->set_apc_dispatcher(apc_dispatcher);
  process->set_callback_dispatcher(callback_dispatcher);
  if (loaded_modules) process->set_module_host(this);
  if (binding.abi == SyscallAbi::Windows) {
    process->set_thread_support(thread_support);
    process->register_main_thread(process->main_thread_id(), thread_teb);
  }
  if (files_) {
    process->attach_file_system(allocator_, *files_);
    if (!working_directory_.empty()) process->files().change_directory(working_directory_.view());
    if (binding.abi == SyscallAbi::Linux) {      // (/proc/self/exe)
      const StringView given = !executable_path_.empty() ? executable_path_.view() : (arguments.size() > 0 && arguments[0].starts_with('/') ? arguments[0] : StringView());
      String clean(allocator_);
      if (!given.empty() && process->files().resolve_from("/", given, &clean) == PathResult::Ok) process->files().set_executable(clean.view());
    }
  }
  modules_ = static_cast<UniquePointer<ModuleSet>&&>(loaded_modules);
  start_ = ProgramStart{binding.arch, image.entry, stack_pointer, argument, argument2, fs_base, gs_base};
  image_ = image;
  process_ = static_cast<UniquePointer<Process>&&>(process);
  return LoadStatus::Ok;
}

bool UserProgram::fork_from(UserProgram& parent, const LinuxProcessState::ForkRequest& request, uint64_t fs_base) {
  Process* from = parent.process();
  if (process_ || !from || from->abi() != SyscallAbi::Linux) return false;
  const ProcessBinding binding{from->abi(), from->arch(), syscall_interface(from->abi(), from->arch())};
  if (!binding.interface) return false;
  files_ = parent.files_;
  processor_count_ = parent.processor_count_;
  if (!working_directory_.assign(parent.working_directory_.view()) || !executable_path_.assign(parent.executable_path_.view())) [[unlikely]] return false;
  if (!space_.copy_from(parent.space_)) [[unlikely]] return false;
  if (parent.image_.vdso_base && !refresh_linux_vdso_data(space_, parent.image_.vdso_base, host_)) return false;      // (this program's host's clock, not the parent's)
  UniquePointer<Process> process = UniquePointer<Process>::make(allocator_, id_, binding, space_, host_);
  if (!process) [[unlikely]] return false;
  process->set_image_information(from->image_information());
  process->create_time = host_.realtime_ns() / 100 + 11644473600ull * 10000000ull;
  process->attach_address_space(space_, from->heap_start());
  process->set_initial_thread_pointers(request.set_tls ? request.tls : fs_base, 0);
  if (files_) process->attach_file_system(allocator_, *files_);
  linuxabi::inherit_fork_state(*process, *from, request);
  start_ = parent.start_;
  start_.fs_base = request.set_tls ? request.tls : fs_base;
  if (request.stack != 0) start_.stack_pointer = request.stack;
  image_ = parent.image_;
  process_ = static_cast<UniquePointer<Process>&&>(process);
  return true;
}

}  // namespace process
