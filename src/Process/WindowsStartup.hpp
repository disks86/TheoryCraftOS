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
#pragma once
#include "Process/StartupSpec.hpp"
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Executable/PeFile.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/ImageLoader.hpp"
#include "Process/Process.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace process {

// Where the 32-bit TEB of a thread of a 32-bit program is, from its TEB (the one the services read): right after it, as under WoW64. It is the thread's FS base.
inline constexpr uint64_t kWindowsTeb32Offset = 0x2000;
// Where the 32-bit PEB of a 32-bit program is, from its (64-bit) PEB: the page after it, as under WoW64 (ProcessWow64Information gives its address). The
// WOW64INFO follows it (at sizeof(PEB32), where RtlWow64GetSharedInfoProcess reads it).
inline constexpr uint64_t kWindowsPeb32Offset = 0x1000;
inline constexpr uint64_t kWindowsPeb32Size = 0x480;


// Where the structures a Windows program expects to find ended up.
struct WindowsStartup {
  uint64_t peb = 0;                 // Process Environment Block: the program's first argument, and gs:[0x60]
  uint64_t teb = 0;                 // Thread Environment Block: the GS base
  uint64_t parameters = 0;          // RTL_USER_PROCESS_PARAMETERS (command line, image path, environment, standard handles)
  uint64_t tls_block = 0;           // this thread's copy of the image's static thread-local data (0 if it has none)
  uint64_t shared_user_data = 0;    // KUSER_SHARED_DATA at its fixed address
  uint64_t ldr = 0;                 // PEB_LDR_DATA: the module lists (see WindowsModule)
  // The image's static TLS as new threads need it: the template (initialised data) and the zero fill after it. Bytes 0 if the image has none.
  TlsTemplate tls[kMaxTlsModules];      // module index (the value of its _tls_index) -> template
  uint32_t tls_count = 0;
};

// A module as the loader list (PEB.Ldr) describes it.
struct WindowsModule {
  StringView name;                  // the base name ("kernel32.dll"; for the program, its file name)
  uint64_t base = 0, size = 0;
  uint64_t entry = 0;               // the entry point address, 0 if none
  bool main = false;                // the program itself (first in the list; left out of the initialization order)
  bool in_init_order = true;
  uint32_t tls_rva = 0, tls_size = 0;      // its TLS directory (0: none)
  StringView directory;             // the Windows folder of its file ("C:\\Program Files\\App\\"); empty: C:\\Windows\\System32
  bool private_layer = false;       // an internal layer of a System32 library only (Windows/tcos_dll_layering.h): listed, but not found by its name
};

struct WindowsStartupInput {
  const StartupSpec* startup = nullptr;             // the startup information (STARTUPINFO, console), or none
  allocators::IAllocator* allocator = nullptr;      // for converting the text to UTF-16
  uint64_t process_id = 0, thread_id = 0;
  uint64_t stack_top = 0, stack_size = 0;
  StringView image_path;                            // as Windows would show it ("C:\\dir\\program.exe")
  StringView command_line;
  StringView current_directory = "/";              // the program's current folder as a path in its world ("/work" is C:\\work\\)
  ArrayView<const StringView> environment;          // "NAME=value" each
  uint32_t processor_count = 1;
  // The loaded modules: the program first, then the libraries in load order. `init_order` lists indexes into `modules` in the order the libraries start in.
  ArrayView<const WindowsModule> modules;
  ArrayView<const uint32_t> init_order;
  bool defer_ldr = false;      // PEB.Ldr stays empty (UserProgram::finish_loading() sets it)
};

// KUSER_SHARED_DATA is mapped here in every Windows process; programs and ntdll read the version and the processor count from it.
constexpr uint64_t kSharedUserDataAddress = 0x7FFE0000ull;
// Brings the clocks of KUSER_SHARED_DATA (InterruptTime, SystemTime, TickCount) up to date; a Windows program's system services do it on entry.
void refresh_shared_user_data(IProcessHost& host);
// KUSER_SHARED_DATA.NumberOfPhysicalPages: the pages of the machine's memory, as NtQuerySystemInformation(SystemBasicInformation) reports them (set once).
void note_shared_user_data_memory(IProcessRuntime& runtime);
// The performance counter (QueryPerformanceCounter) and the interrupt time run at 10 MHz on the CPU's timestamp counter: (TSC - TSC at the kernel's start) /
// ticks_per_us * 10, the same on every core and in every process, and the same clock as the hosts' monotonic_ns() (hardware::uptime_us()). The kernel states
// the rate here once it knows it; with none (0, the default, as in the host tests) the counter is the host's monotonic clock, through the system service. The
// rate and the start go into KUSER_SHARED_DATA (kSharedUserDataTscRate/Start), so ntdll and kernel32 read the clocks in user mode, without a system service, the
// way Windows does: a program's threads ask for the time far more often than for anything else, and each service call takes the process's lock.
void set_performance_counter_rate(uint64_t tsc_ticks_per_us, uint64_t tsc_at_start);
// The counter now, in 100 ns units; false if no rate was set.
bool performance_counter_from_tsc(uint64_t* counter);
// Where in KUSER_SHARED_DATA the rate and the starting TSC go: past the end of Windows' own structure, on the same page (tcos_win.h reads them).
constexpr uint32_t kSharedUserDataTscRate = 0xF00, kSharedUserDataTscStart = 0xF08;
// KUSER_SHARED_DATA.ProcessorFeatures: which PF_ features (winnt.h numbers) this processor has, as IsProcessorFeaturePresent answers them (at 0x274 of the page).
constexpr uint32_t kSharedUserDataProcessorFeatures = 0x274;
void windows_processor_features(uint8_t (&features)[64]);
// Standard handles as the NT services hand them out (see WindowsSyscalls.cpp): input, output, error.
constexpr uint64_t kStdInputHandle = 4, kStdOutputHandle = 8, kStdErrorHandle = 12;

// Maps and fills the PEB, the TEB, the process parameters, the shared data page and the static TLS block of a loaded PE image, in one new region of the
// address space. The image's TLS directory is honoured (the template is copied, the zero fill is zero, the index variable becomes 0, the TEB points at the
// block); TLS callbacks are not run. Reports a version of Windows 10 (10.0.19045). The clocks of the shared data are kept by refresh_shared_user_data().
LoadStatus build_windows_startup(AddressSpace& space, const exe::PeFile& pe, const LoadedImage& image, const WindowsStartupInput& input, WindowsStartup* out);

// A new thread of a Windows program: one region of the address space holding its stack (an allocation of its own: reserved, the top committed, a guard page below that) and
// its TEB and static TLS block (copied from the template, as the first thread's was). The whole region is unmapped when the thread ends.
struct WindowsThreadInput {
  uint64_t peb = 0, process_id = 0, thread_id = 0;
  uint64_t stack_bytes = 0;      // what the stack reserves (rounded up to 64 KiB)
  uint64_t stack_commit = 0;     // what it commits at first, at the top (0: all of it)
  uint64_t address_limit = 0;    // the end of the addresses the stack and the TEB may lie at (NtCreateThreadEx's zero bits), 0 for none
  TlsTemplate tls[kMaxTlsModules];
  uint32_t tls_count = 0;
};
struct WindowsThread {
  uint64_t teb = 0, stack_top = 0, stack_pointer = 0;
  uint64_t region_base = 0, region_size = 0;
};
LoadStatus build_windows_thread(AddressSpace& space, const WindowsThreadInput& input, WindowsThread* out);

}  // namespace process
