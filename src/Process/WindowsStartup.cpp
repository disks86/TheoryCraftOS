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
#include "Process/WindowsStartup.hpp"
#include "Process/WindowsException.hpp"
#include "Process/WindowsRegistry.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Utf16.hpp"
#include "Windows/tcos_dll_layering.h"
#if defined(__x86_64__)
#include <cpuid.h>
#endif

namespace process {

namespace {

constexpr uint64_t kPage = AddressSpace::kPageSize;
constexpr uint64_t kPebSize = kPage, kTebSize = 2 * kPage, kParametersHeader = 0x440;
// A thread of a 32-bit program has two TEBs, as under WoW64: the one above, which the kernel's services read (the program's GS base), and right after it
// (kTeb32Offset, where Windows has it too) the 32-bit one the program itself sees through FS. The kernel fills in what code may read before the 32-bit
// ntdll.dll has run - the stack, the ids, the pointer to itself; ntdll.dll does the rest (the 32-bit PEB, parameters and loader lists are its own).
// After the 32-bit TEB, a page with the thread's WoW64 CPU area (WOW64_CPURESERVED and the thread's WOW64_CONTEXT, which a 64-bit debugger finds through
// TEB64.TlsSlots[WOW64_TLS_CPURESERVED]: RtlWow64GetCpuAreaInfo). On Windows it is at the top of the thread's 64-bit stack, which the 64-bit TEB's stack fields
// describe; a thread of a 32-bit program runs no 64-bit code in user mode here, so its 64-bit "stack" is that page: StackBase is the CPU area, as on Windows,
// and the 32-bit stack, which the program uses, is described by the 32-bit TEB alone.
constexpr uint64_t kTeb32Size = kPage, kCpuAreaPageSize = kPage;
constexpr uint64_t kCpuAreaOffset = kPage - 0x2E0;      // (WOW64_CPURESERVED and what follows it, 0x2D8 bytes, 16-aligned at the top of the page)
uint64_t teb_bytes(const AddressSpace& space) { return space.is_32bit() ? kTebSize + kTeb32Size + kCpuAreaPageSize : kTebSize; }
constexpr uint64_t kMaxStartupBytes = 1ull << 20;
constexpr uint64_t kPlacementHint = 0x00007FF000000000ull;
static_assert(kSharedUserDataAddress == AddressSpace::kWindowsHighest32, "a 32-bit program's top-down places end below the shared user data page");
constexpr uint32_t kTlsDirectory = 9;      // IMAGE_DIRECTORY_ENTRY_TLS

// Writes numbers into the new region through the privileged path (little endian).
class Writer {
 public:
  explicit Writer(AddressSpace& space) : space_(space) {}
  bool ok() const { return ok_; }
  void u8(uint64_t at, uint8_t v) { put(at, v, 1); }
  void u16(uint64_t at, uint16_t v) { put(at, v, 2); }
  void u32(uint64_t at, uint32_t v) { put(at, v, 4); }
  void u64(uint64_t at, uint64_t v) { put(at, v, 8); }
  void bytes(uint64_t at, ConstByteView data) { ok_ = ok_ && space_.write_privileged(at, data); }
  // UNICODE_STRING { USHORT Length; USHORT MaximumLength; PWSTR Buffer; } at `at`.
  void unicode_string(uint64_t at, uint64_t buffer, uint64_t length_bytes, uint64_t capacity_bytes) {
    u16(at, uint16_t(length_bytes));
    u16(at + 2, uint16_t(capacity_bytes));
    u64(at + 8, buffer);
  }

 private:
  void put(uint64_t at, uint64_t v, uint32_t n) {
    uint8_t raw[8];
    for (uint32_t i = 0; i < n; ++i) raw[i] = uint8_t(v >> (8 * i));
    ok_ = ok_ && space_.write_privileged(at, ConstByteView(raw, n));
  }
  AddressSpace& space_;
  bool ok_ = true;
};

void write_teb32(Writer& w, uint64_t teb, uint64_t peb, uint64_t stack_top, uint64_t stack_limit, uint64_t process_id, uint64_t thread_id) {
  const uint64_t teb32 = teb + kWindowsTeb32Offset;
  w.u64(teb + 0x00, teb32);                                 // NT_TIB.ExceptionList of the 64-bit TEB: the 32-bit TEB, as under WoW64
  w.u32(teb32 + 0x00, 0xFFFFFFFFu);                         // ExceptionList: the end of the chain
  w.u32(teb32 + 0x04, static_cast<uint32_t>(stack_top));    // StackBase
  w.u32(teb32 + 0x08, static_cast<uint32_t>(stack_limit));  // StackLimit
  w.u32(teb32 + 0x18, static_cast<uint32_t>(teb32));        // Self
  w.u32(teb32 + 0x20, static_cast<uint32_t>(process_id));   // ClientId
  w.u32(teb32 + 0x24, static_cast<uint32_t>(thread_id));
  w.u32(teb32 + 0x30, static_cast<uint32_t>(peb + kWindowsPeb32Offset));      // ProcessEnvironmentBlock: the 32-bit PEB
  w.u32(teb32 + 0xF70, static_cast<uint32_t>(teb));         // GdiBatchCount: the 64-bit TEB, as WoW64 keeps it there
  w.u32(teb32 + 0xE0C, static_cast<uint32_t>(stack_limit)); // DeallocationStack
  w.u32(teb32 + 0xFDC, static_cast<uint32_t>(-static_cast<int32_t>(kWindowsTeb32Offset)));      // WowTebOffset: where the 64-bit TEB is from here
  // The 64-bit TEB of a thread of a 32-bit program: its "stack" is the page of the CPU area (see kCpuAreaPageSize).
  const uint64_t cpu_page = teb + kTebSize + kTeb32Size, cpu_area = cpu_page + kCpuAreaOffset;
  w.u64(teb + 0x08, cpu_area);                              // StackBase
  w.u64(teb + 0x10, cpu_page);                              // StackLimit
  w.u64(teb + 0x1478, cpu_page);                            // DeallocationStack
  w.u64(teb + 0x1480 + 8 * 1, cpu_area);                    // TlsSlots[WOW64_TLS_CPURESERVED]
  w.u32(teb + 0x180C, static_cast<uint32_t>(kWindowsTeb32Offset));      // WowTebOffset: where the 32-bit TEB is
  w.u16(cpu_area + 2, 0x014C);                              // WOW64_CPURESERVED.Machine: IMAGE_FILE_MACHINE_I386 (the registers follow when the kernel first reads them)
}

// The thread-local data of every module: an array of one block pointer per module (what ThreadLocalStoragePointer points at; a module finds its block with its _tls_index),
// then the blocks. Bytes needed:
constexpr uint64_t kTlsArrayBytes = kMaxTlsModules * 8;      // (room for a pointer for every module that may ever have a block: libraries loaded later add theirs; a 32-bit program's pointers take half of it)
uint64_t tls_bytes_needed(const TlsTemplate* t, uint32_t n) {
  uint64_t total = kTlsArrayBytes;
  for (uint32_t i = 0; i < n; ++i) total += (t[i].bytes + t[i].zero_fill + 15) & ~uint64_t{15};
  return total;
}
// Fills the array and the blocks at `area` (copying the templates) and points the TEB at the array. False if a template cannot be read.
// With `deferred` the TEB's ThreadLocalStoragePointer stays empty (a thread that has not started has no thread-local storage yet): the array's address waits in the unused
// DeallocationBStore slot, and the thread's first code (ntdll's TcosThreadStart) moves it.
bool write_tls(Writer& w, AddressSpace& space, uint64_t teb, uint64_t area, const TlsTemplate* t, uint32_t n, bool deferred = false) {
  const bool narrow = space.is_32bit();      // a 32-bit program: 32-bit pointers in the array, and the array's address in the 32-bit TEB
  uint64_t block = area + kTlsArrayBytes;
  for (uint32_t i = 0; i < n; ++i) {
    if (narrow) w.u32(area + 4 * uint64_t{i}, static_cast<uint32_t>(block));
    else w.u64(area + 8 * uint64_t{i}, block);
    uint8_t chunk[256];
    for (uint64_t done = 0; done < t[i].bytes;) {
      const uint64_t k = t[i].bytes - done < sizeof(chunk) ? t[i].bytes - done : sizeof(chunk);
      if (!space.read_privileged(t[i].address + done, ByteView(chunk, k))) [[unlikely]] return false;      // the template lies outside the image
      w.bytes(block + done, ConstByteView(chunk, k));
      done += k;
    }
    block += (t[i].bytes + t[i].zero_fill + 15) & ~uint64_t{15};
  }
  if (narrow && !deferred) w.u32(teb + kWindowsTeb32Offset + 0x2C, static_cast<uint32_t>(area));      // ThreadLocalStoragePointer of the 32-bit TEB
  else w.u64(teb + (deferred ? 0x1788 : 0x58), area);     // ThreadLocalStoragePointer (deferred: it waits in the 64-bit TEB for either kind of program)
  return true;
}

bool utf16(StringView text, ByteBuffer* out) { return util::append_utf16le(out, text); }

}  // namespace

// The two lowest pages of a stack are never committed (a stack that grows into them has overflowed; see windowsabi::guard_fault).
static void reserve_stack_floor(AddressSpace& space, uint64_t base) {
  constexpr uint64_t kFloor = 2 * AddressSpace::kPageSize;
  PageAttributes attributes;
  attributes.allocation_protect = 0x04;      // PAGE_READWRITE
  attributes.protect = 0x01;                 // PAGE_NOACCESS
  attributes.reserved = true;
  if (space.protect(base, kFloor, 0)) space.set_attributes(base, kFloor, attributes);
}

namespace {

// The page behind KUSER_SHARED_DATA. It belongs to the kernel and is never freed, so the sharing needs no counting. Several cores may refresh it at once: each KSYSTEM_TIME
// is written in the order that lets a reader (High1Time, LowPart, High2Time until High1Time == High2Time) tell a torn value, and a value never goes backwards.
class SharedUserDataPage final : public SharedMemory {
 public:
  void retain() override {}
  void release() override {}
  uint8_t* data() { return page_; }

 private:
  alignas(4096) uint8_t page_[4096] = {};
};
SharedUserDataPage g_shared_user_data;

// Writes `value` into the KSYSTEM_TIME at `offset` unless the time there is already later.
void store_system_time(uint8_t* page, uint32_t offset, uint64_t value) {
  uint32_t* t = reinterpret_cast<uint32_t*>(page + offset);      // (the page is aligned and the offsets are multiples of 4)
  const uint64_t seen = uint64_t(__atomic_load_n(&t[1], __ATOMIC_ACQUIRE)) << 32 | __atomic_load_n(&t[0], __ATOMIC_ACQUIRE);
  if (value < seen) return;
  __atomic_store_n(&t[2], uint32_t(value >> 32), __ATOMIC_RELEASE);      // High2Time first, High1Time last
  __atomic_store_n(&t[0], uint32_t(value), __ATOMIC_RELEASE);
  __atomic_store_n(&t[1], uint32_t(value >> 32), __ATOMIC_RELEASE);
}

void store_u32(uint8_t* page, uint32_t offset, uint32_t value) { __atomic_store_n(reinterpret_cast<uint32_t*>(page + offset), value, __ATOMIC_RELAXED); }
void store_u64(uint8_t* page, uint32_t offset, uint64_t value) { __atomic_store_n(reinterpret_cast<uint64_t*>(page + offset), value, __ATOMIC_RELAXED); }      // (offsets are multiples of 8)

uint64_t g_tsc_ticks_per_us = 0, g_tsc_at_start = 0;

}  // namespace

// KUSER_SHARED_DATA.ProcessorFeatures (64 bytes at 0x274, indexed by the PF_ numbers of winnt.h): what IsProcessorFeaturePresent answers. From CPUID, as
// Windows fills it: an extension the operating system has to switch on (AVX, AVX-512) counts only when XCR0 says it is on. Elsewhere (an x86 program in
// the emulator on another CPU) the baseline every x86-64 processor has. Not claimed: PF_FASTFAIL (int 29h), PF_RDWRFSGSBASE, virtualization.
void windows_processor_features(uint8_t (&features)[64]) {
  for (uint8_t& f : features) f = 0;
  enum : uint32_t { kCx8 = 2, kMmx = 3, k3dNow = 7, kRdtsc = 8, kPae = 9, kSse = 6, kSse2 = 10, kDaz = 11, kNx = 12, kSse3 = 13, kCx16 = 14, kXsave = 17,
                    kRdrand = 28, kRdtscp = 32, kRdpid = 33, kMonitorx = 35, kSsse3 = 36, kSse41 = 37, kSse42 = 38, kAvx = 39, kAvx2 = 40, kAvx512f = 41, kErms = 42 };
#if defined(__x86_64__)
  uint32_t a = 0, b = 0, c = 0, d = 0;
  __cpuid(0, a, b, c, d);
  const uint32_t max_leaf = a;
  __cpuid(0x80000000u, a, b, c, d);
  const uint32_t max_extended = a;
  uint32_t c1 = 0, d1 = 0;
  __cpuid(1, a, b, c1, d1);
  features[kCx8] = (d1 >> 8) & 1;
  features[kMmx] = (d1 >> 23) & 1;
  features[kRdtsc] = (d1 >> 4) & 1;
  features[kPae] = (d1 >> 6) & 1;
  features[kSse] = (d1 >> 25) & 1;
  features[kSse2] = (d1 >> 26) & 1;
  features[kDaz] = features[kSse2];      // (every processor with SSE2 in long mode has denormals-are-zero)
  features[kSse3] = c1 & 1;
  features[kSsse3] = (c1 >> 9) & 1;
  features[kCx16] = (c1 >> 13) & 1;
  features[kSse41] = (c1 >> 19) & 1;
  features[kSse42] = (c1 >> 20) & 1;
  features[kRdrand] = (c1 >> 30) & 1;
  const bool osxsave = (c1 >> 27) & 1;
  features[kXsave] = osxsave;
  uint64_t xcr0 = 0;
  if (osxsave) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    xcr0 = uint64_t{hi} << 32 | lo;
  }
  const bool avx_state = (xcr0 & 6) == 6, avx512_state = avx_state && (xcr0 & 0xE0) == 0xE0;
  features[kAvx] = ((c1 >> 28) & 1) && avx_state;
  if (max_leaf >= 7) {
    uint32_t b7 = 0, c7 = 0, d7 = 0;
    __cpuid_count(7, 0, a, b7, c7, d7);
    features[kAvx2] = ((b7 >> 5) & 1) && features[kAvx];
    features[kAvx512f] = ((b7 >> 16) & 1) && avx512_state;
    features[kErms] = (b7 >> 9) & 1;
    features[kRdpid] = (c7 >> 22) & 1;
  }
  if (max_extended >= 0x80000001u) {
    uint32_t ce = 0, de = 0;
    __cpuid(0x80000001u, a, b, ce, de);
    features[kNx] = (de >> 20) & 1;
    features[kRdtscp] = (de >> 27) & 1;
    features[k3dNow] = (de >> 31) & 1;
    features[kMonitorx] = (ce >> 29) & 1;
  }
#else
  const uint32_t baseline[] = {kCx8, kMmx, kRdtsc, kSse, kSse2, kNx};
  for (uint32_t f : baseline) features[f] = 1;
#endif
}

namespace {

bool map_shared_user_data(AddressSpace& space, uint32_t processor_count) {
  uint8_t* page = g_shared_user_data.data();
  uint8_t features[64];
  windows_processor_features(features);
  for (uint32_t i = 0; i < 64; ++i) __atomic_store_n(page + 0x274 + i, features[i], __ATOMIC_RELAXED);      // ProcessorFeatures
  // XState: which extended register state threads have and how a CONTEXT's XSTATE lays it out (RtlGetEnabledExtendedFeatures, InitializeContext, ...).
  uint8_t xstate[kXStateConfigurationBytes];
  write_xstate_configuration(xstate_layout(), ByteView(xstate));
  for (uint32_t i = 0; i < kXStateConfigurationBytes; ++i) __atomic_store_n(page + kXStateConfigurationAt + i, xstate[i], __ATOMIC_RELAXED);
  store_u32(page, 0x04, 1u << 24);                          // TickCountMultiplier: TickCount counts milliseconds
  store_u32(page, 0x260, 19045);                            // NtBuildNumber
  store_u32(page, 0x264, 1);                                // NtProductType: workstation
  store_u32(page, 0x268, 1u | 9u << 16);                    // ProductTypeIsValid (a byte, 0x268) and NativeProcessorArchitecture (0x26A): PROCESSOR_ARCHITECTURE_AMD64
  store_u32(page, 0x26C, 10);                               // NtMajorVersion
  store_u32(page, 0x270, 0);                                // NtMinorVersion
  store_u32(page, 0x3C0, processor_count);                  // ActiveProcessorCount
  store_u32(page, 0x244, 0x200000);                         // LargePageMinimum: 2 MiB (GetLargePageMinimum)
  store_u64(page, 0x300, 10000000);                         // QpcFrequency: 10 MHz
  store_u64(page, kSharedUserDataTscStart, __atomic_load_n(&g_tsc_at_start, __ATOMIC_RELAXED));
  store_u64(page, kSharedUserDataTscRate, __atomic_load_n(&g_tsc_ticks_per_us, __ATOMIC_RELAXED));      // (0: ntdll asks the kernel for the counter)
  return space.map_shared(kSharedUserDataAddress, 4096, kProtRead, g_shared_user_data.data(), &g_shared_user_data);
}

// RTL_USER_PROCESS_PARAMETERS.Flags of a new process: NORMALIZED (the pointers are addresses), and PROCESS_PARAMS_IMAGE_KEY_MISSING (0x4000) when the image has no key of
// its own under Image File Execution Options (HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\<file name>), which tells the loader
// that it need not look there. Windows leaves the flag out for a process made with a debugger attached (DEBUG_PROCESS): the loader then reads the options itself.
uint32_t parameters_flags(const WindowsStartupInput& input) {
  constexpr uint32_t kNormalized = 1, kImageKeyMissing = 0x4000;
  if ((input.startup && input.startup->debugged) || !input.allocator) return kNormalized;
  StringView file = input.image_path;
  for (uint64_t i = 0; i < input.image_path.size(); ++i) {
    if (input.image_path[i] == '\\' || input.image_path[i] == '/') file = input.image_path.without_prefix(i + 1);
  }
  String key(*input.allocator);
  if (file.empty() || !key.assign("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\") || !key.append(file)) [[unlikely]] return kNormalized | kImageKeyMissing;
  return windowsabi::registry_key_exists(*input.allocator, windowsabi::RegistryHive::LocalMachine, key.view()) ? kNormalized : kNormalized | kImageKeyMissing;
}

}  // namespace

LoadStatus build_windows_startup(AddressSpace& space, const exe::PeFile& pe, const LoadedImage& image, const WindowsStartupInput& input, WindowsStartup* out) {
  if (!input.allocator || input.stack_top < input.stack_size) [[unlikely]] return LoadStatus::Malformed;
  allocators::IAllocator& allocator = *input.allocator;

  // --- the text, as UTF-16, and its sizes
  ByteBuffer image_path(allocator), command_line(allocator), environment(allocator), directory(allocator);
  if (!utf16(input.image_path, &image_path) || !utf16(input.command_line, &command_line) || !utf16("C:", &directory)) [[unlikely]] return LoadStatus::Malformed;
  {
    // C:\dir\ : the folder with backslashes and a trailing one.
    if (input.current_directory.size() > 1) {
      for (char c : input.current_directory) {
        const char converted = c == '/' ? '\\' : c;
        if (!utf16(StringView(&converted, 1), &directory)) [[unlikely]] return LoadStatus::Malformed;
      }
    }
    if (!utf16("\\", &directory)) [[unlikely]] return LoadStatus::Malformed;
  }
  for (const StringView& entry : input.environment) {
    if (!utf16(entry, &environment) || !environment.put16(0)) [[unlikely]] return LoadStatus::Malformed;
  }
  if (!environment.put16(0) || (input.environment.empty() && !environment.put16(0))) [[unlikely]] return LoadStatus::OutOfMemory;      // ends with an empty string (two NULs if empty)
  ByteBuffer window_title(allocator), desktop_info(allocator);
  if (input.startup && (!utf16(input.startup->title, &window_title) || !utf16(input.startup->desktop, &desktop_info))) [[unlikely]] return LoadStatus::Malformed;
  const uint64_t title_bytes = window_title.size(), desktop_bytes = desktop_info.size();
  const ConstByteView runtime_data = input.startup ? input.startup->runtime_data : ConstByteView();      // (RuntimeData: at most 0xFFFF bytes, the kernel checked)
  const uint64_t runtime_bytes = runtime_data.size(), runtime_room = (runtime_bytes + 7) & ~uint64_t{7};      // (kept 8-byte aligned after the strings, with room to align its start)
  const uint64_t path_bytes = image_path.size(), command_bytes = command_line.size(), directory_bytes = directory.size(), environment_bytes = environment.size();

  // --- the static TLS of the program and of the libraries: one template per module that has a TLS directory, numbered in the order they are found
  TlsTemplate tls[kMaxTlsModules];
  uint64_t tls_index_at[kMaxTlsModules] = {};
  uint32_t tls_count = 0;
  auto find_tls = [&](uint64_t base, uint32_t rva, uint32_t size) -> LoadStatus {
    if (space.is_32bit()) {      // IMAGE_TLS_DIRECTORY32: four 32-bit addresses (start, end, index, callbacks), then the size of the zero fill
      if (rva == 0 || size < 0x18) return LoadStatus::Ok;
      if (tls_count == kMaxTlsModules) [[unlikely]] return LoadStatus::Malformed;
      uint8_t raw32[0x18];
      if (!space.read_privileged(base + rva, ByteView(raw32, sizeof(raw32)))) [[unlikely]] return LoadStatus::Malformed;
      auto word32 = [&](uint32_t at) { return uint64_t{raw32[at]} | (uint64_t{raw32[at + 1]} << 8) | (uint64_t{raw32[at + 2]} << 16) | (uint64_t{raw32[at + 3]} << 24); };
      const uint64_t start = word32(0), end = word32(4), zero = word32(0x10);
      if (end < start || end - start > kMaxStartupBytes || zero > kMaxStartupBytes) [[unlikely]] return LoadStatus::Malformed;
      tls[tls_count] = TlsTemplate{start, end - start, zero};
      tls_index_at[tls_count] = word32(8);
      ++tls_count;
      return LoadStatus::Ok;
    }
    if (rva == 0 || size < 0x28) return LoadStatus::Ok;
    if (tls_count == kMaxTlsModules) [[unlikely]] return LoadStatus::Malformed;
    uint8_t raw[0x28];
    if (!space.read_privileged(base + rva, ByteView(raw, sizeof(raw)))) [[unlikely]] return LoadStatus::Malformed;
    auto word = [&](uint32_t at) { uint64_t v = 0; for (uint32_t i = 0; i < 8; ++i) v |= uint64_t{raw[at + i]} << (8 * i); return v; };
    const uint64_t start = word(0), end = word(8);
    const uint64_t zero = raw[0x20] | (uint32_t{raw[0x21]} << 8) | (uint32_t{raw[0x22]} << 16) | (uint32_t{raw[0x23]} << 24);
    if (end < start || end - start > kMaxStartupBytes || zero > kMaxStartupBytes) [[unlikely]] return LoadStatus::Malformed;
    tls[tls_count] = TlsTemplate{start, end - start, zero};
    tls_index_at[tls_count] = word(0x10);
    ++tls_count;
    return LoadStatus::Ok;
  };
  if (input.modules.empty()) {
    uint32_t rva = 0, size = 0;
    if (pe.directory(kTlsDirectory, &rva, &size)) { const LoadStatus st = find_tls(image.base, rva, size); if (st != LoadStatus::Ok) [[unlikely]] return st; }
  } else {
    for (const WindowsModule& m : input.modules) { const LoadStatus st = find_tls(m.base, m.tls_rva, m.tls_size); if (st != LoadStatus::Ok) [[unlikely]] return st; }
  }
  const uint64_t tls_total = tls_bytes_needed(tls, tls_count);

  // --- one region: PEB | TEB | parameters and strings | TLS array and block
  uint64_t strings_at = kParametersHeader;
  const uint64_t directory_room = directory_bytes + 2 > 520 ? directory_bytes + 2 : 520;      // (MAX_PATH characters, as Windows keeps the current directory)
  const uint64_t strings_bytes = path_bytes + command_bytes + directory_room + environment_bytes + title_bytes + desktop_bytes + runtime_room + 40;      // (the three strings are followed by a NUL each: 6 of the 16)
  uint64_t parameters_bytes = 0, tls_bytes = 0, total = 0;
  if (strings_bytes > kMaxStartupBytes || !AddressSpace::round_up(strings_at + strings_bytes, &parameters_bytes)) [[unlikely]] return LoadStatus::Malformed;
  if (!AddressSpace::round_up(tls_total, &tls_bytes)) [[unlikely]] return LoadStatus::Malformed;
  // The loader lists: PEB_LDR_DATA, and per module a LDR_DATA_TABLE_ENTRY with its two names.
  constexpr uint64_t kLdrHeader = 0x60, kEntrySize = 0x140, kPerModule = 1024;
  uint64_t ldr_bytes = 0;
  if (!input.modules.empty() && !AddressSpace::round_up(kLdrHeader + input.modules.size() * kPerModule, &ldr_bytes)) [[unlikely]] return LoadStatus::Malformed;
  // A 32-bit program has, as under WoW64, its 32-bit PEB (and the WOW64INFO after it) in the page after the PEB, and 32-bit process parameters of its own with
  // their own copies of the strings (the environment is shared): what the program, and a 64-bit one looking at it, read before its ntdll.dll has run.
  const bool wow64 = space.is_32bit();
  const uint64_t peb_bytes = wow64 ? kPebSize + kPage : kPebSize;
  constexpr uint64_t kShellInfoBytes = 2;      // (an empty string: its NUL)
  uint64_t parameters32_bytes = 0;
  if (wow64 && !AddressSpace::round_up(kParametersHeader + path_bytes + command_bytes + directory_room + title_bytes + desktop_bytes + kShellInfoBytes + runtime_room + 40, &parameters32_bytes))
    [[unlikely]] return LoadStatus::Malformed;
  total = peb_bytes + teb_bytes(space) + parameters_bytes + parameters32_bytes + tls_bytes + ldr_bytes;
  uint64_t base = 0;
  if (!space.find_free(total, kPlacementHint, &base) || !space.map(base, total, kProtRead | kProtWrite)) [[unlikely]] return LoadStatus::OutOfMemory;
  if (input.stack_size > 4 * AddressSpace::kPageSize) reserve_stack_floor(space, input.stack_top - input.stack_size);
  const uint64_t peb = base, teb = base + peb_bytes, parameters = teb + teb_bytes(space), parameters32 = parameters + parameters_bytes,
                 tls_area = parameters32 + parameters32_bytes, ldr = tls_area + tls_bytes;
  const uint64_t tls_block = tls_count ? tls_area + kTlsArrayBytes : 0;

  Writer w(space);
  // --- the parameters (RTL_USER_PROCESS_PARAMETERS, pointers absolute: flag NORMALIZED)
  uint64_t cursor = parameters + strings_at;
  const uint64_t path_at = cursor, command_at = path_at + path_bytes + 2, directory_at = command_at + command_bytes + 2, environment_at = directory_at + directory_room;      // (zeroed memory: each string ends in a NUL, as Windows has it)
  w.bytes(path_at, image_path.view());
  w.bytes(command_at, command_line.view());
  w.bytes(directory_at, directory.view());
  w.bytes(environment_at, environment.view());
  const uint64_t title_at = environment_at + environment_bytes + 2, desktop_at = title_at + title_bytes + 2;
  w.bytes(title_at, window_title.view());
  w.bytes(desktop_at, desktop_info.view());
  const uint64_t shell_info_at = desktop_at + desktop_bytes + 2;      // (ShellInfo: empty, its NUL in the block as Windows has it)
  const uint64_t runtime_at = (shell_info_at + kShellInfoBytes + 7) & ~uint64_t{7};      // RuntimeData: the bytes of the parent's lpReserved2
  w.bytes(runtime_at, runtime_data);
  w.u32(parameters + 0x00, uint32_t(parameters_bytes));      // MaximumLength
  w.u32(parameters + 0x04, uint32_t(parameters_bytes));      // Length
  w.u32(parameters + 0x08, parameters_flags(input));          // Flags: RTL_USER_PROC_PARAMS_NORMALIZED, and PROCESS_PARAMS_IMAGE_KEY_MISSING
  w.u64(parameters + 0x20, kStdInputHandle);
  w.u64(parameters + 0x28, kStdOutputHandle);
  w.u64(parameters + 0x30, kStdErrorHandle);
  w.unicode_string(parameters + 0x38, directory_at, directory_bytes, directory_room);      // CurrentDirectory.DosPath
  w.unicode_string(parameters + 0x60, path_at, path_bytes, path_bytes + 2);                    // ImagePathName
  w.unicode_string(parameters + 0x70, command_at, command_bytes, command_bytes + 2);            // CommandLine
  w.u64(parameters + 0x80, environment_at);                                                 // Environment
  w.u64(parameters + 0x3F0, environment_bytes);
  w.u64(parameters + 0x10, 0x1000);                         // ConsoleHandle: the console the first program has
  if (input.startup) {
    const StartupSpec& st = *input.startup;
    w.u64(parameters + 0x10, st.console_handle);          // ConsoleHandle
    w.u32(parameters + 0x18, st.console_flags);            // ConsoleFlags
    w.u32(parameters + 0x408, st.process_group == 0xFFFFFFFFu ? uint32_t(input.process_id) : st.process_group);      // ProcessGroupId
    w.u32(parameters + 0x88, st.x);                        // StartingX
    w.u32(parameters + 0x8C, st.y);
    w.u32(parameters + 0x90, st.x_size);                   // CountX
    w.u32(parameters + 0x94, st.y_size);
    w.u32(parameters + 0x98, st.x_chars);                  // CountCharsX
    w.u32(parameters + 0x9C, st.y_chars);
    w.u32(parameters + 0xA0, st.fill_attribute);
    w.u32(parameters + 0xA4, st.flags);                    // WindowFlags
    w.u32(parameters + 0xA8, st.show_window);              // ShowWindowFlags
  }
  w.unicode_string(parameters + 0xB0, title_at, title_bytes, title_bytes + 2);      // WindowTitle
  w.unicode_string(parameters + 0xC0, desktop_at, desktop_bytes, desktop_bytes + 2);      // DesktopInfo
  w.unicode_string(parameters + 0xD0, shell_info_at, 0, kShellInfoBytes);      // ShellInfo
  if (runtime_bytes) w.unicode_string(parameters + 0xE0, runtime_at, runtime_bytes, runtime_bytes);      // RuntimeData (what GetStartupInfo gives as cbReserved2 and lpReserved2)

  // --- the PEB
  w.u64(peb + 0x08, ~uint64_t{0});                  // Mutant
  w.u64(peb + 0x10, image.base);                    // ImageBaseAddress
  w.u64(peb + 0x20, parameters);                    // ProcessParameters
  w.u32(peb + 0xB8, input.processor_count);         // NumberOfProcessors
  w.u32(peb + 0x118, 10);                           // OSMajorVersion
  w.u32(peb + 0x11C, 0);                            // OSMinorVersion
  w.u16(peb + 0x120, 19045);                        // OSBuildNumber
  w.u32(peb + 0x124, 2);                            // OSPlatformId: VER_PLATFORM_WIN32_NT
  w.u32(peb + 0x2C0, 1);                            // SessionId
  w.u64(peb + 0xC0, uint64_t(-25920000000000ll));   // CriticalSectionTimeout: 30 days

  if (wow64) {
    // --- the 32-bit process parameters: the 32-bit layout (RTL_USER_PROCESS_PARAMETERS32), strings of their own in the block, normalized
    auto string32 = [&](uint64_t at, uint64_t buffer, uint64_t length_bytes, uint64_t capacity_bytes) {      // UNICODE_STRING32 { USHORT, USHORT, ULONG Buffer }
      w.u16(at, uint16_t(length_bytes));
      w.u16(at + 2, uint16_t(capacity_bytes));
      w.u32(at + 4, uint32_t(buffer));
    };
    const uint64_t p32 = parameters32;
    const uint64_t path32 = p32 + kParametersHeader, command32 = path32 + path_bytes + 2, directory32 = command32 + command_bytes + 2;
    const uint64_t title32 = directory32 + directory_room, desktop32 = title32 + title_bytes + 2, shell32 = desktop32 + desktop_bytes + 2;
    w.bytes(path32, image_path.view());
    w.bytes(command32, command_line.view());
    w.bytes(directory32, directory.view());
    w.bytes(title32, window_title.view());
    w.bytes(desktop32, desktop_info.view());
    const uint64_t runtime32 = (shell32 + kShellInfoBytes + 7) & ~uint64_t{7};
    w.bytes(runtime32, runtime_data);
    w.u32(p32 + 0x00, uint32_t(parameters32_bytes));       // MaximumLength
    w.u32(p32 + 0x04, uint32_t(parameters32_bytes));       // Length
    w.u32(p32 + 0x08, parameters_flags(input));            // Flags
    w.u32(p32 + 0x10, uint32_t(input.startup ? input.startup->console_handle : 0x1000));      // ConsoleHandle
    w.u32(p32 + 0x14, input.startup ? input.startup->console_flags : 0);                       // ConsoleFlags
    w.u32(p32 + 0x18, uint32_t(kStdInputHandle));
    w.u32(p32 + 0x1C, uint32_t(kStdOutputHandle));
    w.u32(p32 + 0x20, uint32_t(kStdErrorHandle));
    string32(p32 + 0x24, directory32, directory_bytes, directory_room);      // CurrentDirectory.DosPath
    string32(p32 + 0x38, path32, path_bytes, path_bytes + 2);                // ImagePathName
    string32(p32 + 0x40, command32, command_bytes, command_bytes + 2);       // CommandLine
    w.u32(p32 + 0x48, uint32_t(environment_at));                             // Environment (the one block both read)
    if (input.startup) {
      const StartupSpec& st = *input.startup;
      const uint32_t numbers[9] = {st.x, st.y, st.x_size, st.y_size, st.x_chars, st.y_chars, st.fill_attribute, st.flags, st.show_window};
      for (uint32_t i = 0; i < 9; ++i) w.u32(p32 + 0x4C + 4 * i, numbers[i]);      // StartingX ... ShowWindowFlags
      w.u32(p32 + 0x29C, st.process_group == 0xFFFFFFFFu ? uint32_t(input.process_id) : st.process_group);      // ProcessGroupId
    }
    string32(p32 + 0x70, title32, title_bytes, title_bytes + 2);             // WindowTitle
    string32(p32 + 0x78, desktop32, desktop_bytes, desktop_bytes + 2);       // DesktopInfo
    string32(p32 + 0x80, shell32, 0, kShellInfoBytes);                       // ShellInfo
    if (runtime_bytes) string32(p32 + 0x88, runtime32, runtime_bytes, runtime_bytes);      // RuntimeData
    w.u32(p32 + 0x290, uint32_t(environment_bytes));                         // EnvironmentSize

    // --- the 32-bit PEB (the x86 offsets of Windows 10); the 32-bit ntdll.dll adds the loader lists
    const uint64_t peb32 = peb + kWindowsPeb32Offset;
    w.u32(peb32 + 0x04, 0xFFFFFFFFu);                      // Mutant
    w.u32(peb32 + 0x08, uint32_t(image.base));            // ImageBaseAddress
    w.u32(peb32 + 0x10, uint32_t(p32));                   // ProcessParameters
    w.u32(peb32 + 0x64, input.processor_count);           // NumberOfProcessors
    w.u64(peb32 + 0x70, uint64_t(-25920000000000ll));     // CriticalSectionTimeout
    w.u32(peb32 + 0xA4, 10);                              // OSMajorVersion
    w.u32(peb32 + 0xA8, 0);                               // OSMinorVersion
    w.u16(peb32 + 0xAC, 19045);                           // OSBuildNumber
    w.u32(peb32 + 0xB0, 2);                               // OSPlatformId
    w.u32(peb32 + 0x1D4, 1);                              // SessionId
    // --- WOW64INFO, after the 32-bit PEB: the page size and machine of this system, the CPU (x86-64 itself, WOW64_CPUFLAGS_MSFT64) and the machine it runs.
    // There is no emulator here, so no cross-process work list (SectionHandle and CrossProcessWorkList stay 0, as on an x86-64 Windows).
    const uint64_t info = peb32 + kWindowsPeb32Size;
    w.u32(info + 0x00, uint32_t(kPage));                  // NativeSystemPageSize
    w.u32(info + 0x04, 0x01);                             // CpuFlags: WOW64_CPUFLAGS_MSFT64
    w.u16(info + 0x20, 0x8664);                           // NativeMachineType: IMAGE_FILE_MACHINE_AMD64
    w.u16(info + 0x22, 0x014C);                           // EmulatedMachineType: IMAGE_FILE_MACHINE_I386
  }

  // --- the TEB (NT_TIB first)
  w.u64(teb + 0x00, ~uint64_t{0});                  // ExceptionList (unused on x64)
  w.u64(teb + 0x08, input.stack_top);               // StackBase
  w.u64(teb + 0x10, input.stack_top - input.stack_size);      // StackLimit
  w.u64(teb + 0x20, 0x1e00);                        // FiberData / Version: a thread that is not a fiber has the version here
  w.u64(teb + 0x30, teb);                           // Self
  w.u64(teb + 0x40, input.process_id);              // ClientId.UniqueProcess
  w.u64(teb + 0x48, input.thread_id);               // ClientId.UniqueThread
  w.u64(teb + 0x60, peb);                           // ProcessEnvironmentBlock
  w.u64(teb + 0x7D8, input.process_id);             // RealClientId
  w.u64(teb + 0x7E0, input.thread_id);
  w.unicode_string(teb + 0x1258, teb + 0x1268, 0, 522);      // StaticUnicodeString
  w.u64(teb + 0x1478, input.stack_top - input.stack_size);    // DeallocationStack
  if (space.is_32bit()) write_teb32(w, teb, peb, input.stack_top, input.stack_top - input.stack_size, input.process_id, input.thread_id);
  if (!write_tls(w, space, teb, tls_area, tls, tls_count)) [[unlikely]] return LoadStatus::Malformed;
  for (uint32_t i = 0; i < tls_count; ++i) if (tls_index_at[i] != 0) w.u32(tls_index_at[i], i);      // _tls_index = the module's number

  // --- the loader lists
  if (!input.modules.empty()) {
    const uint64_t count = input.modules.size();
    // LIST_ENTRY heads at ldr + 0x10 (load order), 0x20 (memory order, the same here), 0x30 (initialization order).
    w.u32(ldr + 0x00, 0x58);                           // Length
    w.u8(ldr + 0x04, 1);                               // Initialized
    auto entry_at = [&](uint64_t i) { return ldr + kLdrHeader + i * kPerModule; };
    // The three chains: a list of entry addresses through the link at `link_offset` of each, closed on the head.
    auto chain = [&](uint64_t head, uint64_t link_offset, const uint64_t* members, uint64_t n) {
      uint64_t previous = head;
      for (uint64_t k = 0; k < n; ++k) {
        const uint64_t link = entry_at(members[k]) + link_offset;
        w.u64(previous, link);                         // previous.Flink = this
        w.u64(link + 8, previous);                     // this.Blink = previous
        previous = link;
      }
      w.u64(previous, head);                           // last.Flink = head
      w.u64(head + 8, previous);                       // head.Blink = last
    };
    List<uint64_t> all(allocator), init(allocator);
    for (uint64_t i = 0; i < count; ++i) if (!all.push_back(i)) [[unlikely]] return LoadStatus::OutOfMemory;
    for (uint32_t index : input.init_order) {
      if (index >= count) [[unlikely]] return LoadStatus::Malformed;
      if (!init.push_back(index)) [[unlikely]] return LoadStatus::OutOfMemory;
    }
    chain(ldr + 0x10, 0x00, all.view().data(), all.count());
    chain(ldr + 0x20, 0x10, all.view().data(), all.count());
    chain(ldr + 0x30, 0x20, init.view().data(), init.count());
    for (uint64_t i = 0; i < count; ++i) {
      const WindowsModule& m = input.modules[i];
      if (m.name.size() > 100) [[unlikely]] return LoadStatus::Malformed;
      const uint64_t entry = entry_at(i);
      ByteBuffer base_name(allocator), full_name(allocator);
      if (!utf16(m.name, &base_name)) [[unlikely]] return LoadStatus::Malformed;
      if (m.main) {
        if (!utf16(input.image_path, &full_name)) [[unlikely]] return LoadStatus::Malformed;
      } else if (!utf16(m.directory.empty() ? StringView("C:\\Windows\\System32\\") : m.directory, &full_name) || !utf16(m.name, &full_name)) [[unlikely]] {
        return LoadStatus::Malformed;
      }
      if (base_name.size() + full_name.size() + 8 > kPerModule - kEntrySize) [[unlikely]] return LoadStatus::Malformed;
      const uint64_t strings = entry + kEntrySize;
      w.bytes(strings, base_name.view());
      w.bytes(strings + base_name.size() + 2, full_name.view());
      w.u64(entry + 0x30, m.base);                     // DllBase
      w.u64(entry + 0x38, m.entry);                    // EntryPoint
      w.u32(entry + 0x40, uint32_t(m.size));           // SizeOfImage
      w.unicode_string(entry + 0x48, strings + base_name.size() + 2, full_name.size(), full_name.size() + 2);      // FullDllName
      w.unicode_string(entry + 0x58, strings, base_name.size(), base_name.size() + 2);                               // BaseDllName
      w.u32(entry + 0x68, (m.main ? 0x20 : 0x4) | (m.private_layer ? TCOS_LDRP_PRIVATE_LAYER : 0));      // Flags: LDRP_IMAGE_DLL
      w.u16(entry + 0x6C, 0xFFFF);                     // LoadCount: static
      w.u16(entry + 0x6E, m.tls_rva ? 0xFFFF : 0);     // TlsIndex: -1 for a module with thread-local data
    }
    if (!input.defer_ldr) w.u64(peb + 0x18, ldr);      // PEB.Ldr
  }
  if (!w.ok()) [[unlikely]] return LoadStatus::Malformed;

  // --- KUSER_SHARED_DATA: one page of the kernel's that every Windows process maps (read-only); refresh_shared_user_data() keeps its clocks running
  if (!map_shared_user_data(space, input.processor_count)) [[unlikely]] return LoadStatus::OutOfMemory;

  for (uint32_t i = 0; i < tls_count; ++i) out->tls[i] = tls[i];
  out->tls_count = tls_count;
  out->peb = peb;
  out->teb = teb;
  out->parameters = parameters;
  out->tls_block = tls_block;
  out->shared_user_data = kSharedUserDataAddress;
  out->ldr = input.modules.empty() ? 0 : ldr;
  return LoadStatus::Ok;
}

LoadStatus build_windows_thread(AddressSpace& space, const WindowsThreadInput& input, WindowsThread* out) {
  // The stack is an allocation of its own, as Windows lays it out: `reserve` bytes of which the top `commit` are committed, a guard page (PAGE_GUARD) below them that the
  // stack grows through (see guard_fault), the rest reserved. The TEB and the static TLS block follow it, another allocation.
  constexpr uint64_t kPage = AddressSpace::kPageSize, kGranularity = AddressSpace::kWindowsGranularity, kMaxReserve = 1ull << 40, kPlacement = 0x00007FE000000000ull;
  uint64_t reserve = 0, commit = 0, tls_bytes = 0;
  if (input.tls_count > kMaxTlsModules) [[unlikely]] return LoadStatus::Malformed;
  for (uint32_t i = 0; i < input.tls_count; ++i) if (input.tls[i].bytes > kMaxStartupBytes || input.tls[i].zero_fill > kMaxStartupBytes) [[unlikely]] return LoadStatus::Malformed;
  if (input.stack_bytes == 0 || input.stack_bytes > kMaxReserve) [[unlikely]] return LoadStatus::Malformed;
  reserve = (input.stack_bytes + kGranularity - 1) & ~(kGranularity - 1);
  commit = input.stack_commit == 0 || input.stack_commit > reserve ? reserve : (input.stack_commit + kPage - 1) & ~(kPage - 1);
  if (!AddressSpace::round_up(tls_bytes_needed(input.tls, input.tls_count), &tls_bytes)) [[unlikely]] return LoadStatus::Malformed;
  const uint64_t thread_bytes = teb_bytes(space) + tls_bytes, total = reserve + thread_bytes;
  uint64_t base = 0;
  const uint64_t top = space.is_32bit() ? AddressSpace::kWindowsHighest32 : AddressSpace::kUserTop;
  const uint64_t high = input.address_limit != 0 && input.address_limit < top ? input.address_limit : top;
  bool found = input.address_limit == 0 && !space.is_32bit() && space.find_free_in(total, kPlacement, high, kGranularity, false, &base);
  if (!found) found = space.find_free_in(total, AddressSpace::kWindowsLowest, high, kGranularity, false, &base);
  if (!found || !space.map(base, reserve, 0)) [[unlikely]] return LoadStatus::OutOfMemory;
  const uint64_t stack_top = base + reserve, teb = stack_top, tls_area = teb + teb_bytes(space);
  if (!space.map(teb, thread_bytes, kProtRead | kProtWrite)) [[unlikely]] { space.unmap(base, reserve); return LoadStatus::OutOfMemory; }
  PageAttributes attributes;
  attributes.allocation_protect = 0x04;      // PAGE_READWRITE
  attributes.protect = 0x01;                 // (reserved: PAGE_NOACCESS)
  attributes.reserved = true;
  bool laid_out = space.set_attributes(base, reserve, attributes) && space.protect(stack_top - commit, commit, kProtRead | kProtWrite) &&
                  space.set_page_protect(stack_top - commit, commit, 0x04, false);
  if (laid_out && commit + kPage <= reserve) laid_out = space.set_page_protect(stack_top - commit - kPage, kPage, 0x04 | 0x100, false);      // the guard page (committed, inaccessible)
  attributes.protect = 0x04;
  attributes.reserved = false;
  laid_out = laid_out && space.set_attributes(teb, thread_bytes, attributes);
  if (!laid_out) [[unlikely]] { space.unmap(base, total); return LoadStatus::OutOfMemory; }
  const uint64_t limit = stack_top - commit;
  Writer w(space);
  w.u64(teb + 0x00, ~uint64_t{0});
  w.u64(teb + 0x08, stack_top);                     // StackBase
  w.u64(teb + 0x10, limit);                         // StackLimit: the lowest committed page
  w.u64(teb + 0x20, 0x1e00);                        // FiberData / Version
  w.u64(teb + 0x30, teb);                           // Self
  w.u64(teb + 0x40, input.process_id);              // ClientId
  w.u64(teb + 0x48, input.thread_id);
  w.u64(teb + 0x60, input.peb);
  w.u64(teb + 0x7D8, input.process_id);             // RealClientId
  w.u64(teb + 0x7E0, input.thread_id);
  w.unicode_string(teb + 0x1258, teb + 0x1268, 0, 522);      // StaticUnicodeString
  w.u64(teb + 0x1478, base);                        // DeallocationStack
  if (space.is_32bit()) write_teb32(w, teb, input.peb, stack_top, base, input.process_id, input.thread_id);
  if (space.is_32bit()) w.u32(teb + kWindowsTeb32Offset + 0x08, uint32_t(limit));      // (its StackLimit too)
  if (!write_tls(w, space, teb, tls_area, input.tls, input.tls_count, true)) [[unlikely]] { space.unmap(base, total); return LoadStatus::Malformed; }
  if (!w.ok()) [[unlikely]] { space.unmap(base, total); return LoadStatus::Malformed; }
  out->teb = teb;
  out->stack_top = stack_top;
  out->stack_pointer = windows_initial_stack_pointer(stack_top);
  out->region_base = base;
  out->region_size = total;
  return LoadStatus::Ok;
}

}  // namespace process

namespace process {

void set_performance_counter_rate(uint64_t tsc_ticks_per_us, uint64_t tsc_at_start) {
  __atomic_store_n(&g_tsc_at_start, tsc_at_start, __ATOMIC_RELAXED);
  __atomic_store_n(&g_tsc_ticks_per_us, tsc_ticks_per_us, __ATOMIC_RELAXED);
}

bool performance_counter_from_tsc(uint64_t* counter) {
#if defined(__x86_64__)
  const uint64_t rate = __atomic_load_n(&g_tsc_ticks_per_us, __ATOMIC_RELAXED);
  if (!rate) return false;
  const uint64_t tsc = __builtin_ia32_rdtsc(), start = __atomic_load_n(&g_tsc_at_start, __ATOMIC_RELAXED);
  *counter = (tsc > start ? tsc - start : 0) / rate * 10;      // (the formula of tcos_win.h: the two never disagree)
  return true;
#else
  (void)counter;
  return false;
#endif
}

void note_shared_user_data_memory(IProcessRuntime& runtime) {
  uint8_t* page = g_shared_user_data.data();
  if (__atomic_load_n(reinterpret_cast<uint32_t*>(page + 0x2E8), __ATOMIC_RELAXED) != 0) return;      // (the memory of the machine does not change)
  uint64_t total = 0, available = 0;
  runtime.memory_status(&total, &available);
  const uint64_t pages = total / 4096;
  store_u32(page, 0x2E8, pages > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(pages));      // NumberOfPhysicalPages: SYSTEM_BASIC_INFORMATION's
}

// 100 ns units since 1601 for the wall clock; the interrupt time and the tick count run from the boot.
// It runs from system services and from the timer tick on any core at once: one writer at a time (a caller that finds another one at work leaves the page to it,
// which writes a time as new); store_system_time never puts back an older time, so readers see the clocks only go forward. (Safe in an interrupt: no waiting, no allocation.)
void refresh_shared_user_data(IProcessHost& host) {
  static uint32_t writing = 0;
  if (__atomic_exchange_n(&writing, 1u, __ATOMIC_ACQUIRE) != 0) return;
  uint8_t* page = g_shared_user_data.data();
  const uint64_t interrupt = host.monotonic_ns() / 100;
  store_system_time(page, 0x08, interrupt);                                                    // InterruptTime
  store_system_time(page, 0x14, host.realtime_ns() / 100 + 11644473600ull * 10000000ull);      // SystemTime
  store_system_time(page, 0x320, interrupt / 10000);                                          // TickCount (milliseconds)
  __atomic_store_n(&writing, 0u, __ATOMIC_RELEASE);
}

}  // namespace process
