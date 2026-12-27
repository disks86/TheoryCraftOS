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
#include "Process/Win32k/Win32k.hpp"
#include "Kernel/UserMode.hpp"
#include "Process/ImageCache.hpp"
#include "Process/ImageFileCache.hpp"
#include "Process/WindowsStartup.hpp"
#include "Process/LinuxProcess.hpp"
#include "Hardware/CentralProcessingUnit/ICentralProcessingUnit.hpp"
#include "Kernel/Delay.hpp"
#include "Executable/ExecutableKind.hpp"
#include "Process/Objects.hpp"
#include "Process/WindowsException.hpp"
#include "Utility/ByteStream.hpp"
#include "Process/WindowsMailslots.hpp"
#include "Process/WindowsRegistry.hpp"
#include "Process/WindowsMemory.hpp"
#include "Process/WindowsPipes.hpp"
#include "Process/WindowsSockets.hpp"
#include "Process/WindowsThreads.hpp"
#include "console.hpp"

#if defined(__x86_64__)

extern "C" {
extern uint8_t tcos_tramp_begin[], tcos_tramp_syscall[], tcos_tramp_exit[], tcos_tramp_isr_slot[], tcos_tramp_end[];
void tcos_isr_common();
[[noreturn]] void tcos_resume_frame(kernel::Frame* frame);
}

namespace kernel {
namespace usermode {

namespace {

constexpr uint32_t kMsrEfer = 0xC0000080, kMsrStar = 0xC0000081, kMsrLstar = 0xC0000082, kMsrFmask = 0xC0000084, kMsrKernelGsBase = 0xC0000102, kMsrGsBase = 0xC0000101;
constexpr uint64_t kEferSce = 1, kEferNxe = 1u << 11;
constexpr uint64_t kCr0AlignmentMask = uint64_t{1} << 18;      // CR0.AM
constexpr uint64_t kFlagsTrap = 0x100, kFlagsInterrupt = 0x200, kFlagsDirection = 0x400, kFlagsIopl = 0x3000, kFlagsNested = 0x4000, kFlagsAlign = 0x40000;
constexpr uint64_t kPageSize = 4096;
constexpr uint32_t kMaxRanges = 3 + 128;      // trampoline code, interrupt table, the data of up to 128 cores... see Core in ThreadScheduler.cpp
constexpr uint64_t kStubSize = 16;

struct __attribute__((packed)) TablePointer {
  uint16_t limit;
  uint64_t base;
};
struct Gate {
  uint16_t offset_low, selector;
  uint8_t ist, type_attributes;
  uint16_t offset_middle;
  uint32_t offset_high, reserved;
};
static_assert(sizeof(Gate) == 16);

// The one lock and wake-up of the waiting for threads and for the synchronization objects that processes share.
class SystemSync final : public process::ISystemSync {
 public:
  void lock() override { mutex_.lock(); }
  void unlock() override { mutex_.unlock(); }
  bool wait(uint64_t timeout_ns) override {
    uint64_t us = 0;
    if (timeout_ns != ~uint64_t{0}) us = timeout_ns / 1000 + 1;
    return changed_.wait(mutex_, us);
  }
  void notify_all() override { changed_.notify_all(); }
  uint64_t now_ns() override {
    const uint64_t per_us = hardware::tsc_ticks_per_us() ? hardware::tsc_ticks_per_us() : 1;
    return hardware::read_tsc() / per_us * 1000 + (hardware::read_tsc() % per_us) * 1000 / per_us;
  }

 private:
  Mutex mutex_;
  ConditionVariable changed_;
};

struct State {
  allocators::IAllocator* allocator = nullptr;
  SystemSync* sync = nullptr;      // (made once and kept: the state has no destructor to run at exit)
  process::ObjectManager* objects = nullptr;
  uint8_t* code = nullptr;          // the copy of the entry stubs
  uint64_t code_bytes = 0;
  Gate* idt = nullptr;
  bool nx = false;
  bool ready = false;
  process::AddressRange ranges[kMaxRanges];
  uint32_t range_count = 0;
  uint32_t cores_loaded = 0;
};
State g;

uint64_t rdmsr(uint32_t msr) {
  uint32_t low, high;
  __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
  return (uint64_t{high} << 32) | low;
}
void wrmsr(uint32_t msr, uint64_t value) { __asm__ volatile("wrmsr" ::"c"(msr), "a"(static_cast<uint32_t>(value)), "d"(static_cast<uint32_t>(value >> 32))); }
uint64_t read_cr3() {
  uint64_t v;
  __asm__ volatile("movq %%cr3, %0" : "=r"(v));
  return v;
}
uint64_t read_cr2() {
  uint64_t v;
  __asm__ volatile("movq %%cr2, %0" : "=r"(v));
  return v;
}
uint64_t address_of(const void* p) { return reinterpret_cast<uint64_t>(p); }
uint64_t address_of(void (*function)()) { return reinterpret_cast<uint64_t>(function); }

// Where the copy of a symbol in the trampoline lives.
uint64_t copy_of(const uint8_t* symbol) { return address_of(g.code) + (address_of(symbol) - address_of(tcos_tramp_begin)); }

uint64_t tss_descriptor_low(uint64_t base, uint32_t limit) {
  return (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (uint64_t{0x89} << 40) | (uint64_t{(limit >> 16) & 0xF} << 48) | ((base >> 24 & 0xFF) << 56);
}

// Loads this core's descriptor tables, the SYSCALL registers and the kernel's side of the entry area. Runs on the core it sets up.
void load_core(void* argument) {
  const uint32_t core = static_cast<uint32_t>(address_of(argument));
  UserEntry* entry = core_user_entry(core);
  entry->kernel_cr3 = read_cr3();
  entry->entry_stack_top = core_entry_stack_top(core);
  entry->tramp_exit = copy_of(tcos_tramp_exit);
  for (uint64_t& slot : entry->gdt) slot = 0;
  entry->gdt[1] = 0x00AF9A000000FFFFull;      // 0x08 kernel code, 64-bit
  entry->gdt[2] = 0x00CF92000000FFFFull;      // 0x10 kernel data
  entry->gdt[kSelectorUserCode32 >> 3] = 0x00CFFA000000FFFFull;      // 0x23 user code, 32-bit (ring 3): compatibility mode, for 32-bit Windows programs
  entry->gdt[kSelectorUserData >> 3] = 0x00CFF2000000FFFFull;        // 0x2B user data and stack (ring 3), flat
  entry->gdt[kSelectorUserCode >> 3] = 0x00AFFA000000FFFFull;        // 0x33 user code, 64-bit (ring 3)
  entry->gdt[kGdtSlotUserTeb] = teb_segment_descriptor(0);           // 0x53 the 32-bit TEB: its base follows the running thread's FS base (ThreadScheduler)
  const uint64_t tss = address_of(entry->tss);
  entry->gdt[kSelectorTss >> 3] = tss_descriptor_low(tss, 103);
  entry->gdt[(kSelectorTss >> 3) + 1] = tss >> 32;
  entry->tss[1] = static_cast<uint32_t>(entry->entry_stack_top);      // RSP0: where an interrupt from ring 3 lands
  entry->tss[2] = static_cast<uint32_t>(entry->entry_stack_top >> 32);
  entry->tss[25] = 104u << 16;                                          // I/O map base: past the end of the TSS, so no port is open to user mode
  const TablePointer gdt = {sizeof(entry->gdt) - 1, address_of(entry->gdt)};
  const TablePointer idt = {static_cast<uint16_t>(256 * sizeof(Gate) - 1), address_of(g.idt)};
  const uint64_t flags = irq_save();
  __asm__ volatile("lgdt %0" ::"m"(gdt) : "memory");
  __asm__ volatile("ltr %0" ::"r"(kSelectorTss) : "memory");
  __asm__ volatile("lidt %0" ::"m"(idt) : "memory");
  // A 32-bit program addresses its data through DS, ES and SS and its TEB through FS, and compatibility mode checks those segments (a 64-bit program's are
  // ignored, so nothing loads them otherwise): DS, ES and GS are the flat user data segment from here on, on every core, as on Windows and Linux (programs
  // read them, and Windows' exception CONTEXTs report them). Nothing in the kernel uses them; interrupts and returns leave them alone. FS is each thread's
  // own (the 32-bit TEB segment for Windows threads, null for Linux ones): the thread switch loads it (see switch_user_segments).
  // Loading GS clears its base, which is the kernel's per-core base while the kernel runs: it is put back.
  {
    const uint64_t kernel_gs = rdmsr(kMsrGsBase);
    __asm__ volatile("mov %0, %%ds\n mov %0, %%es\n mov %0, %%gs" ::"r"(static_cast<uint32_t>(kSelectorUserData)) : "memory");
    wrmsr(kMsrGsBase, kernel_gs);
  }
  // Global pages would survive the switch of page tables and could shadow a user address.
  uint64_t cr4;
  __asm__ volatile("movq %%cr4, %0" : "=r"(cr4));
  if (cr4 & (1u << 7)) __asm__ volatile("movq %0, %%cr4" ::"r"(cr4 & ~uint64_t{1u << 7}) : "memory");
  // Interrupts save the x87/SSE state only; the AVX and AVX-512 registers (which the kernel uses only in threads of its own made for that, the assistant's src/Ai/WorkerPool) go with their thread at each switch (see enable_extended_state),
  // so programs may use them. Without XSAVE support user mode is told there is none (CPUID reports OSXSAVE clear).
  if (!enable_extended_state()) {
    __asm__ volatile("movq %%cr4, %0" : "=r"(cr4));
    if (cr4 & (1u << 18)) __asm__ volatile("movq %0, %%cr4" ::"r"(cr4 & ~uint64_t{1u << 18}) : "memory");
  }
  // Alignment checking: ring-3 code that sets EFLAGS.AC gets a fault (vector 17) at a misaligned access, as on Windows and Linux (STATUS_DATATYPE_MISALIGNMENT,
  // SIGBUS/BUS_ADRALN). It never applies in ring 0.
  uint64_t cr0;
  __asm__ volatile("movq %%cr0, %0" : "=r"(cr0));
  if (!(cr0 & kCr0AlignmentMask)) __asm__ volatile("movq %0, %%cr0" ::"r"(cr0 | kCr0AlignmentMask) : "memory");
  wrmsr(kMsrEfer, rdmsr(kMsrEfer) | kEferSce);
  // SYSCALL loads CS 0x08 / SS 0x10. The SYSRET half is unused (user mode is entered with IRET) but holds what Linux and Windows put there: 0x23, from which SYSRET
  // would make CS 0x33 and SS 0x2B.
  wrmsr(kMsrStar, (uint64_t{kSelectorUserCode32 & ~3u} << 48) | (uint64_t{kSelectorCode} << 32));
  wrmsr(kMsrLstar, copy_of(tcos_tramp_syscall));
  wrmsr(kMsrFmask, kFlagsTrap | kFlagsInterrupt | kFlagsDirection | kFlagsIopl | kFlagsNested | kFlagsAlign);
  wrmsr(kMsrKernelGsBase, 0);
  irq_restore(flags);
  __atomic_add_fetch(&g.cores_loaded, 1, __ATOMIC_SEQ_CST);
}

// The registers of an interrupted user context as a CONTEXT-style record, and back.
// With TCOS_TRACE_SERVICE_FAILURES: every NT service of a Windows program that answers an error status (0xC0000000 and up) is said on the debug console,
// with the program's id, the service's number (src/Windows/tcos_syscalls.h) and its first two arguments. For finding out why a program gives up.
#ifdef TCOS_TRACE_SERVICE_FAILURES
// A program's debug text (OutputDebugString's exception record, in the 64-bit layout: the text's address is the second parameter, at 0x28) is said
// here too, whether a debugger listens or not: the libraries' own traces come this way (kernel32's TCOS_TRACE_MISSING_PROCS).
void trace_debug_text(process::Process& process, const process::SyscallRequest& request) {
  uint64_t code = 0, address = 0;
  // (a 32-bit program's record has the 32-bit layout - its 32-bit ntdll passes it as it is -: the text's address is the second parameter, at 0x18)
  const bool wow = process.address_space() && process.address_space()->is_32bit();
  if (!process.read_user_u64(request.args[0], &code) || (code & 0xFFFFFFFFu) != 0x40010006u || !process.read_user_u64(request.args[0] + (wow ? 0x18 : 0x28), &address)) return;
  if (wow) address &= 0xFFFFFFFFu;
  char text[200];
  uint32_t length = 0;
  while (length + 1 < sizeof(text)) {
    uint8_t byte = 0;
    if (!process.read_user(address + length, ByteView(&byte, 1)) || byte == 0) break;
    text[length++] = (byte >= 0x20 && byte < 0x7F) ? static_cast<char>(byte) : '.';
  }
  text[length] = 0;
  console::puts("debug text: pid ");
  console::put_dec(static_cast<int64_t>(process.id()));
  console::puts(" ");
  console::puts(text);
  console::puts("\n");
}
void trace_service_failure(process::Process& process, const process::SyscallRequest& request, uint64_t result) {
  if (process.abi() == process::SyscallAbi::Windows && request.number == 501) trace_debug_text(process, request);      // NtTcosDebugException
  if (process.abi() != process::SyscallAbi::Windows || request.number >= 0x1000 || (result & 0xFFFFFFFFu) < 0xC0000000u) return;      // (the window system's services answer values, not statuses)
  console::puts("service failed: pid ");
  console::put_dec(static_cast<int64_t>(process.id()));
  console::puts(" service ");
  console::put_dec(static_cast<int64_t>(request.number));
  console::puts(" status ");
  console::put_hex(result & 0xFFFFFFFFu);
  console::puts(" arguments ");
  console::put_hex(request.args[0]);
  console::puts(" ");
  console::put_hex(request.args[1]);
  if (request.number == 41 && request.args[0] == ~uint64_t{0} && request.args[1] % 4 == 0 && request.args[1] != 0) {      // NtDuplicateObject of an own handle: its kind
    console::puts(" kind ");
    console::put_dec(static_cast<int64_t>(process.files().kind(request.args[1] / 4 - 1)));
  }
  // the name of what was opened: NtOpenKey / NtOpenKeyEx / NtCreateFile (OBJECT_ATTRIBUTES third), NtQueryAttributesFile (first): OBJECT_ATTRIBUTES.ObjectName -> UNICODE_STRING
  // (NtLoadModule, 50: its first argument is the UNICODE_STRING of the path itself)
  const int attributes_at = (request.number == 302 || request.number == 303 || request.number == 10) ? 2 : (request.number == 15 || request.number == 50) ? 0 : -1;
  if (attributes_at >= 0) {
    uint64_t name = 0, buffer = 0, length = 0;
    const bool direct = request.number == 50;
    if ((direct ? (name = request.args[0]) != 0 : process.read_user_u64(request.args[attributes_at] + 0x10, &name)) && name && process.read_user_u64(name, &length) &&
        process.read_user_u64(name + 8, &buffer)) {
      char text[120];
      uint32_t n = 0;
      for (uint64_t at = 0; at + 2 <= (length & 0xFFFFu) && n + 1 < sizeof(text); at += 2) {
        uint8_t unit[2] = {};
        if (!process.read_user(buffer + at, ByteView(unit, 2))) break;
        text[n++] = (unit[1] == 0 && unit[0] >= 0x20 && unit[0] < 0x7F) ? static_cast<char>(unit[0]) : '?';
      }
      text[n] = 0;
      console::puts(request.number == 302 || request.number == 303 ? " key " : " name ");
      console::puts(text);
    }
  }
  console::puts("\n");
}
#else
inline void trace_service_failure(process::Process&, const process::SyscallRequest&, uint64_t) {}
#endif

void frame_to_context(const Frame& frame, process::X86Context* c) {
  const uint64_t* in[16] = {&frame.rax, &frame.rcx, &frame.rdx, &frame.rbx, &frame.rsp, &frame.rbp, &frame.rsi, &frame.rdi,
                            &frame.r8, &frame.r9, &frame.r10, &frame.r11, &frame.r12, &frame.r13, &frame.r14, &frame.r15};
  for (uint32_t i = 0; i < 16; ++i) c->gpr[i] = *in[i];
  c->rip = frame.rip;
  c->rflags = frame.rflags;
  for (uint32_t i = 0; i < 512; ++i) c->fpu[i] = frame.fpu[i];
}
void context_to_frame(const process::X86Context& c, Frame* frame) {
  uint64_t* out[16] = {&frame->rax, &frame->rcx, &frame->rdx, &frame->rbx, &frame->rsp, &frame->rbp, &frame->rsi, &frame->rdi,
                       &frame->r8, &frame->r9, &frame->r10, &frame->r11, &frame->r12, &frame->r13, &frame->r14, &frame->r15};
  for (uint32_t i = 0; i < 16; ++i) *out[i] = c.gpr[i];
  frame->rip = c.rip;
  frame->rflags = c.rflags;
  for (uint32_t i = 0; i < 512; ++i) frame->fpu[i] = c.fpu[i];
}

// The extended registers (AVX, AVX-512) of the calling thread, which are live on this core while it is in the kernel (the kernel uses them only in threads of its own: src/Ai/WorkerPool), and the
// components of them that X86Context holds: they go into a CONTEXT's XSTATE and come back from one.
constexpr uint32_t kExtendedAreaBytes = 3072;      // (an XSAVE area of AVX and AVX-512 in the standard layout is 2688 bytes)
uint64_t extended_components() { return extended_state_mask() & process::xstate_layout().enabled; }

// The calling thread's extended registers into `c` (all the components: present, and in use as the processor says).
void capture_extended_state(process::X86Context* c) {
  const uint64_t components = extended_components();
  if (!components) return;
  alignas(64) uint8_t area[kExtendedAreaBytes] = {};
  if (!save_extended_state(ByteView(area))) [[unlikely]] return;
  const process::XStateLayout& layout = process::xstate_layout();
  const ConstByteView saved(area);
  const uint64_t in_use = ByteReader{saved.subview(process::kXStateLegacyBytes, 8)}.le64() & components;      // XSTATE_BV
  for (uint64_t left = components; left; left &= left - 1) {
    const uint32_t feature = uint32_t(__builtin_ctzll(left));
    const ByteView registers = process::xstate_component(*c, feature);
    if (in_use >> feature & 1) registers.copy_from(saved.subview(layout.offset[feature], registers.size()));
    else registers.fill(0);
  }
  c->xstate_present = components;
  c->xstate_in_use = in_use;
}

Task* current_task();

// The calling thread's hardware breakpoints into `c`, and from it (if it holds them) - those of a 32-bit program below 4 GiB.
void capture_debug_registers(process::X86Context* c) {
  const DebugRegisters registers = debug_registers();
  for (uint32_t i = 0; i < 4; ++i) c->dr[i] = registers.address[i];
  c->dr[process::X86Context::kDr6] = registers.status;
  c->dr[process::X86Context::kDr7] = registers.control;
  c->debug_present = true;
}
void restore_debug_registers(const process::X86Context& c) {
  if (!c.debug_present) return;
  DebugRegisters registers;
  for (uint32_t i = 0; i < 4; ++i) registers.address[i] = c.dr[i];
  registers.status = c.dr[process::X86Context::kDr6];
  registers.control = c.dr[process::X86Context::kDr7];
  Task* task = current_task();
  const bool narrow = task && task->program.process() && task->program.process()->arch() == process::UserArch::X86_32;
  set_debug_registers(registers, narrow ? 0x80000000ull : process::AddressSpace::kUserTop);
}

// The components `c` carries become the calling thread's (those not in use get their initial state); the others stay as they are.
void restore_extended_state(const process::X86Context& c) {
  const uint64_t components = c.xstate_present & extended_components();
  if (!components) return;
  alignas(64) uint8_t area[kExtendedAreaBytes] = {};
  if (!save_extended_state(ByteView(area))) [[unlikely]] return;      // (what the thread has now, MXCSR among it: XRSTOR of the AVX state loads that too)
  const process::XStateLayout& layout = process::xstate_layout();
  const ByteView image(area);
  const uint64_t had = ByteReader{ConstByteView(area).subview(process::kXStateLegacyBytes, 8)}.le64();
  const uint64_t in_use = (had & ~components) | (c.xstate_in_use & components);
  ByteWriter header{image.subview(process::kXStateLegacyBytes, process::kXStateHeaderBytes)};
  header.le64(in_use);      // XSTATE_BV
  header.zeros(process::kXStateHeaderBytes - 8);      // XCOMP_BV 0 (the standard layout) and the reserved bytes, which XRSTOR wants zero
  for (uint64_t left = components & in_use; left; left &= left - 1) {
    const uint32_t feature = uint32_t(__builtin_ctzll(left));
    const ConstByteView registers = process::xstate_component(c, feature);
    image.subview(layout.offset[feature], registers.size()).copy_from(registers);
  }
  load_extended_state(image, components);
}

Task* pin_task(uint64_t pid);
void unpin(Task* task);

// A Linux thread is about to go back to user mode with the registers in `frame` (after a system call, `call`; at a timer tick): the signals that wait for it are
// acted on, which may point the frame at a handler (linuxabi::deliver_signals). Called with the program's lock held. False if a signal ended the program.
bool linux_signals(process::Process* process, Frame* frame, const process::linuxabi::InterruptedCall* call) {
  if (!process::linuxabi::signals_wanted(*process)) return true;
  process::X86Context context;
  frame_to_context(*frame, &context);
  if (process::linuxabi::deliver_signals(*process, &context, call)) context_to_frame(context, frame);
  return !process->exited();
}

// The thread is about to end: whoever waits for the program may now join its CPU thread.
void thread_ends_now(UserThread* t) {
  if (__atomic_sub_fetch(&t->task->running_threads, 1, __ATOMIC_ACQ_REL) == 0) {
    t->task->program.process()->release_handles();      // (the last one: nothing else touches the table)
    if (t->task->parent_id != 0) {      // the program that made it is told that a child has ended (SIGCHLD, for a Linux program)
      if (Task* parent = pin_task(t->task->parent_id)) {
        parent->program.process()->post_linux_signal(17);
        unpin(parent);
      }
    }
  }
  __atomic_store_n(&t->finished, true, __ATOMIC_RELEASE);
  t->task->changed.notify_all();
}

UserThread* current_user_thread() {
  Thread* t = current_thread();
  return t ? static_cast<UserThread*>(t->user_context) : nullptr;
}
Task* current_task() {
  UserThread* u = current_user_thread();
  return u ? u->task : nullptr;
}

// Has the program been asked to end: by request_kill(), or because the job it belongs to was ended (the flag in the job is read without a lock: this runs from the timer tick).
bool kill_pending(Task* task) {
  if (__atomic_load_n(&task->kill_requested, __ATOMIC_ACQUIRE)) return true;
  uint32_t code = 0;
  process::ObjectManager* objects = process::system_objects();
  if (objects && objects->job_kill_for(task->program.process()->id(), &code)) {
    task->kill_code = code;
    __atomic_store_n(&task->kill_requested, true, __ATOMIC_RELEASE);
    task->killed = true;
    return true;
  }
  return false;
}

// ProcessInstrumentationCallback of a 64-bit Windows program: the thread enters user mode at the process's callback instead of at frame->rip, which it finds
// in R10 (the callback ends with a jump there). `service`: the way back from a system service, which on Windows is SYSRET, whose RCX is the address the thread
// goes on at - the callback's.
void instrument_user_entry(process::Process* process, Frame* frame, bool service) {
  if (process->abi() != process::SyscallAbi::Windows || process->arch() != process::UserArch::X86_64) return;
  const uint64_t callback = process->instrumentation_callback();
  if (callback == 0) return;
  frame->r10 = frame->rip;
  frame->rip = callback;
  if (service) frame->rcx = callback;
}

// A thread of a Windows program enters user mode the first time at ntdll's LdrInitializeThunk, as on Windows: the registers it starts with (its start routine's,
// or what SetThreadContext gave it before it ran - what GetThreadContext shows meanwhile) go into a CONTEXT below its stack pointer, which
// LdrInitializeThunk(CONTEXT*, ntdll's base) continues from with NtContinue(TestAlert): the APCs queued for the thread before it ran are delivered there, before its
// start routine. A 64-bit thread gets the arguments in RCX and RDX (and the process's instrumentation callback sees this entry); a 32-bit one - into the 32-bit
// ntdll - finds them on its stack as a call leaves them (stdcall). The thread starts as it is if its stack cannot hold the CONTEXT.
void enter_thread_initializer(Task* task, Frame* frame) {
  process::Process* process = task->program.process();
  const uint64_t initializer = process->thread_initializer();
  if (initializer == 0 || process->abi() != process::SyscallAbi::Windows) return;
  const bool narrow = process->arch() == process::UserArch::X86_32;
  if (frame->cs != (narrow ? kSelectorUserCode32 : kSelectorUserCode)) return;
  const uint64_t context_bytes = narrow ? 0x2CC : 0x4D0;
  // CONTEXT_AMD64 | CONTROL | INTEGER | SEGMENTS | FLOATING_POINT at 0x30; CONTEXT_i386 | CONTROL | INTEGER | SEGMENTS | FLOATING_POINT | EXTENDED_REGISTERS at 0
  constexpr uint8_t kContextFull[4] = {0x0F, 0x00, 0x10, 0x00}, kContextFull32[4] = {0x2F, 0x00, 0x01, 0x00};
  const uint64_t stack = narrow ? frame->rsp & 0xFFFFFFFFull : frame->rsp;
  if (stack < context_bytes + 0x100) [[unlikely]] return;
  const uint64_t at = (stack - context_bytes) & ~uint64_t{narrow ? 15 : 63};
  process::X86Context context;
  frame_to_context(*frame, &context);
  task->mutex.lock();
  bool stored = narrow ? process->write_user(at, ConstByteView(kContextFull32, 4)) : process->write_user(at + 0x30, ConstByteView(kContextFull, 4));
  stored = stored && process::store_context(*process, at, context);
  if (narrow && stored) {      // (the return address - none - and the two arguments)
    uint8_t arguments[12] = {};
    for (uint32_t b = 0; b < 4; ++b) {
      arguments[4 + b] = uint8_t(at >> (8 * b));
      arguments[8 + b] = uint8_t(process->ntdll_base() >> (8 * b));
    }
    stored = process->write_user(at - 12, ConstByteView(arguments));
  }
  task->mutex.unlock();
  if (!stored) [[unlikely]] return;
  frame->rip = initializer;
  if (narrow) {
    frame->rsp = at - 12;
    return;
  }
  frame->rcx = at;
  frame->rdx = process->ntdll_base();
  frame->rsp = at - 8;      // (as after a call)
  instrument_user_entry(process, frame, false);
}

// The thread `ut` of a Windows program goes back to user mode with `frame`: a user APC queued for it - a special one, or any with `any` - is delivered there
// (process::windowsabi::deliver_user_apc): the frame becomes the entry into ntdll's KiUserApcDispatcher. `after_wait`: the service was an alertable wait that ended
// with STATUS_USER_APC. True if the thread now enters the dispatcher. The program's lock is held.
bool deliver_user_apc(process::Process* process, UserThread* ut, Frame* frame, bool any, bool after_wait) {
  if (!any && !process::Process::any_special_apc_queued()) return false;
  process::X86Context at;
  frame_to_context(*frame, &at);
  const bool entered = process::windowsabi::deliver_user_apc(*process, ut->id, &at, any, after_wait);
  if (entered) context_to_frame(at, frame);
  else frame->rax = at.gpr[process::X86Context::kRax];      // (STATUS_SUCCESS for a wait that only APCs without a routine ended)
  return entered;
}

// The thread was asked to stop (SuspendThread) or to end (TerminateThread by another thread). With the program's lock held and interrupts on: a thread told to end ends (its
// stack goes, and the process with its last thread); one told to stop keeps its registers, says it is parked, and waits to be resumed (it may find other registers in the
// frame then: SetThreadContext). True if the thread has ended and must leave.
// A thread of a 64-bit Windows program whose context was set (NtSetContextThread) while it was in a system service, with the trap flag set in the new context: on
// Windows the single-step exception comes as the service returns, at the new instruction pointer and before that instruction runs, where after NtContinue or for a
// thread that was stopped in user mode the trap comes after the first instruction (as the processor's own). The frame becomes the dispatch of that exception; false
// (the frame unchanged, the processor's trap after the first instruction) if it cannot be dispatched. The program's lock is held.
bool trap_at_service_return(Task* task, Frame* frame) {
  process::Process* process = task->program.process();
  if (!(frame->rflags & 0x100) || process->abi() != process::SyscallAbi::Windows || process->arch() != process::UserArch::X86_64 || process->exception_dispatcher() == 0)
    return false;
  process::X86Context at, entry;
  frame_to_context(*frame, &at);
  capture_extended_state(&at);
  capture_debug_registers(&at);
  process::ExceptionInfo info;
  if (!process::fault_to_exception(1, 0, 0, &at, &info)) [[unlikely]] return false;
  if (!process::dispatch_exception(*process, at, info, process->exception_dispatcher(), &entry)) [[unlikely]] return false;
  context_to_frame(entry, frame);
  return true;
}

bool stop_point(UserThread* ut, Frame* frame) {
  Task* task = ut->task;
  process::Process* process = task->program.process();
  while (true) {
    if (process->exited() || kill_pending(task)) break;      // (the caller deals with the end of the program)
    if (__atomic_load_n(&ut->terminate_requested, __ATOMIC_ACQUIRE)) {
      if (process::Process::ThreadRecord* record = process->find_thread(ut->id)) process::windowsabi::end_thread(*process, *record, ut->terminate_code);
      return true;
    }
    if (!__atomic_load_n(&ut->suspend_requested, __ATOMIC_ACQUIRE)) break;
    if (!ut->parked) {
      frame_to_context(*frame, &ut->saved);
      capture_extended_state(&ut->saved);
      capture_debug_registers(&ut->saved);
      ut->parked = true;
      task->changed.notify_all();
    }
    task->changed.wait(task->mutex, 0);
  }
  if (ut->parked) {
    ut->parked = false;
    if (ut->context_dirty) {
      context_to_frame(ut->saved, frame);
      restore_extended_state(ut->saved);
      restore_debug_registers(ut->saved);
      ut->context_dirty = false;
      if (ut->in_call) trap_at_service_return(task, frame);      // (set while it was in a system service)
    }
  }
  return false;
}

// Timer tick in user mode: a program that was told to stop gets its instruction pointer moved to page zero, which is never mapped. Its next step is a page
// fault, which on_user_fault() recognises as the end the program was asked for.
void on_user_tick(Frame* frame) {
  Task* task = current_task();
  if (task && (kill_pending(task) || task->program.process()->exited())) {
    frame->rip = 0;
  } else if (UserThread* u = current_user_thread()) {      // asked to stop or end: send it to address 0 (the fault there is how it gets into the kernel in a state it can wait in)
    u->tick_rip = frame->rip;
    // The clock interrupt keeps KUSER_SHARED_DATA's clocks going, as on Windows: a program reading them in a loop sees them move without a system service.
    if (task && task->program.process()->abi() == process::SyscallAbi::Windows) process::refresh_shared_user_data(task->program.process()->host());
    // (a Linux thread that a signal waits for goes the same way: its handler is entered from there)
    process::Process* process = task ? task->program.process() : nullptr;
    const bool signal = process && process->abi() == process::SyscallAbi::Linux && process::linuxabi::signal_hint(*process, u->id, process->host().monotonic_ns());
    // (and a Windows thread that a special user APC was queued for, which is delivered while it runs, as on Windows: from the fault the thread is sent to)
    bool special_apc = false;
    if (process && process->abi() == process::SyscallAbi::Windows && process::Process::any_special_apc_queued()) {
      const process::Process::ThreadRecord* record = process->find_thread(u->id);
      special_apc = record && process::Process::special_apc_queued(*record);
    }
    if (!u->redirected && (signal || special_apc || __atomic_load_n(&u->suspend_requested, __ATOMIC_ACQUIRE) || __atomic_load_n(&u->terminate_requested, __ATOMIC_ACQUIRE))) {
      u->saved_rip = frame->rip;
      u->redirected = true;
      frame->rip = 0;
    }
  }
}

// SYSCALL from user mode (the stub made it look like an interrupt): the registers are in the frame.
Frame* on_syscall(Frame* frame, void*) {
  UserThread* self = current_user_thread();
  if (!self) [[unlikely]] panic("system call from a thread that is not a user program", frame);
  Task* task = self->task;
  process::Process* process = task->program.process();
  irq_enable();      // the frame is saved: the call may take as long as it needs and be preempted
  self->call_service = frame->rax;
  // (the instrumentation callback hears of the way back only from a service that started while it was set, as on Windows)
  const bool instrumented_call = process->instrumentation_callback() != 0;
  self->call_rip = frame->rip;
  self->call_rsp = frame->rsp;
  ++self->calls;
  self->in_call = true;
  if (process->exited()) { thread_ends_now(self); exit_thread(); }      // another thread ended the program
  if (kill_pending(task)) {
    task->killed = true;
    process->terminate(task->kill_code);
    thread_ends_now(self);
    exit_thread();
  }
  task->mutex.lock();      // the process's lock: the call, and what follows it, change the process's tables
  process::X86UserRegisters regs;
  regs.rax = frame->rax; regs.rcx = frame->rcx; regs.rdx = frame->rdx; regs.rbx = frame->rbx; regs.rsp = frame->rsp; regs.rbp = frame->rbp;
  regs.rsi = frame->rsi; regs.rdi = frame->rdi; regs.r8 = frame->r8; regs.r9 = frame->r9; regs.r10 = frame->r10; regs.r11 = frame->r11;
  process::SyscallRequest request;
  self->syscall_frame = frame;
  if ((frame->vector & 0xFF) == kVectorSyscall32) {
    // INT 2E. Only a 32-bit Windows program has a use for it: anything else gets "no such service" (a 64-bit program's services are reached by SYSCALL).
    uint64_t first_four[4] = {};
    bool readable = process->arch() == process::UserArch::X86_32;
    for (uint32_t i = 0; readable && i < 4; ++i) readable = process->read_user_u64((frame->rdx & 0xFFFFFFFFu) + uint64_t{i} * 8, &first_four[i]);
    if (process->arch() != process::UserArch::X86_32) {
      frame->rax = 0xC000001Cu;      // STATUS_INVALID_SYSTEM_SERVICE
    } else if (!readable) {
      frame->rax = 0xC0000005u;      // STATUS_ACCESS_VIOLATION: the arguments are not there
    } else {
      process::decode_x86_32_windows(static_cast<uint32_t>(frame->rax), static_cast<uint32_t>(frame->rdx), ArrayView<const uint64_t>(first_four, 4), &request);
      frame->rax = process->syscall(request) & 0xFFFFFFFFu;
      trace_service_failure(*process, request, frame->rax);
    }
  } else if (process::decode_x86_64(process->abi(), regs, &request)) {
    frame->rax = process->syscall(request);
    trace_service_failure(*process, request, frame->rax);
  } else {
    frame->rax = ~uint64_t{37};      // -ENOSYS
  }
  self->syscall_frame = nullptr;
  process::Process::LinuxThreadState::CloneRequest clone;
  if (process->take_clone(&clone) && !task->start_linux_thread(*frame, clone)) frame->rax = uint64_t(-int64_t{11});      // clone()/clone3(): -EAGAIN if no thread
  process::LinuxProcessState::ForkRequest fork;
  if (process->take_fork(&fork) && !task->start_fork(*frame, fork)) {      // fork(): -EAGAIN if no process
    process::linuxabi::fork_failed(*process, fork.pid);
    frame->rax = uint64_t(-int64_t{11});
  }
  uint64_t fs = 0, gs = 0;
  const bool fs_changed = process->take_fs_change(&fs), gs_changed = process->take_gs_change(&gs);
  if (fs_changed || gs_changed) set_current_user_bases(fs_changed, fs, gs_changed, gs);      // arch_prctl
  bool alive = !process->exited();
  uint32_t thread_code = 0;
  bool thread_ends = process->take_thread_exit(&thread_code);
  uint64_t context_at = 0;
  bool set_context = false, to_dispatcher = false;
  // How the thread goes back, for the instrumentation callback: as from any service, into a dispatcher (an exception the service raised), or not as the
  // kernel's return at all (NtContinue; a wrapped service's hop into ntdll's C function, which on Windows is no call of the kernel).
  enum class Entry : uint8_t { Service, Dispatcher, None } entry_kind = Entry::Service;
  if (alive && !thread_ends && process->take_context_restore(&context_at, &set_context, &to_dispatcher)) {      // NtContinue, or NtSetContextThread of the calling thread
    entry_kind = to_dispatcher ? Entry::Dispatcher : set_context ? Entry::Service : Entry::None;
    process::X86Context context;
    frame_to_context(*frame, &context);
    const uint64_t service_status = frame->rax;
    if (process::apply_context(*process, context_at, &context)) {
      context_to_frame(context, frame);
      restore_extended_state(context);      // (with CONTEXT_XSTATE: the extended registers it carries; with CONTEXT_DEBUG_REGISTERS, the breakpoints)
      restore_debug_registers(context);
      // NtSetContextThread of a 64-bit program's own thread goes back the way any service does on Windows (SYSRET): RAX is the service's status, whatever
      // CONTEXT_INTEGER said, and RCX and R11 are the instruction pointer and the flags it goes on with. (NtContinue loads every register as it is.)
      if (set_context && process->abi() == process::SyscallAbi::Windows && process->arch() == process::UserArch::X86_64) {
        frame->rax = service_status;
        frame->rcx = frame->rip;
        frame->r11 = frame->rflags;
      }
      if (set_context) trap_at_service_return(task, frame);
    } else {
      process->terminate(process::kStatusAccessViolation);
      alive = false;
    }
  }
  uint64_t resume_at = 0;
  bool hopped = false;
  if (alive && !thread_ends && process->take_resume_at(&resume_at)) {      // a wrapped service: on to ntdll's C function, with its first argument back in RCX
    frame->rip = resume_at;
    frame->rcx = frame->r10;
    entry_kind = Entry::None;
    hopped = true;
  }
  // A Windows thread's user APCs: delivered as the service returns, through KiUserApcDispatcher (the hop into ntdll's C function is no return of the kernel's,
  // and a thread that is to enter KiUserExceptionDispatcher does that first: the APC waits for its next return).
  bool apcs_after_wait = false;
  const bool any_apc = process->take_user_apc_request(&apcs_after_wait);
  if (alive && !thread_ends && !hopped && entry_kind != Entry::Dispatcher && process->abi() == process::SyscallAbi::Windows &&
      deliver_user_apc(process, self, frame, any_apc, apcs_after_wait)) {
    entry_kind = Entry::Dispatcher;
  }
  if (alive && !thread_ends && process->abi() == process::SyscallAbi::Linux) {
    // rt_sigreturn: the registers the handler interrupted come back from its frame. Then, for any call: the signals that wait for this thread.
    const bool returned = process->take_signal_return();
    if (returned) {
      process::X86Context context;
      frame_to_context(*frame, &context);
      if (process::linuxabi::signal_return(*process, &context)) {
        context_to_frame(context, frame);
      } else {      // the frame is gone: SIGSEGV
        process->linux_state().exit_signal = 11;
        process->terminate(128 + 11);
      }
    }
    const process::linuxabi::InterruptedCall call{request.number, process::linuxabi::call_restarts(process->arch(), request), request.args[0]};
    alive = !process->exited() && linux_signals(process, frame, returned ? nullptr : &call);
  }
  if (alive && !thread_ends && stop_point(self, frame)) thread_ends = true;      // SuspendThread / TerminateThread from another thread
  if (alive && kill_pending(task)) {      // asked to stop while the call ran (or in it)
    task->killed = true;
    process->terminate(task->kill_code);
    alive = false;
  }
  // The call may have changed the memory layout: rebuild the page tables and hand the new ones to this thread's siblings and core.
  if (alive || thread_ends) {
    if (!task->sync_tables()) {
      console::puts("user program: out of memory for page tables\n");
      process->terminate(0xFF);
      alive = false;
    }
  }
  if (alive && !thread_ends) {
    if (entry_kind == Entry::Dispatcher || (entry_kind == Entry::Service && instrumented_call)) instrument_user_entry(process, frame, entry_kind == Entry::Service);
  }
  if (!alive || thread_ends) thread_ends_now(self);
  self->in_call = false;
  task->mutex.unlock();
  if (!alive || thread_ends) exit_thread();
  irq_disable();      // the way back is not re-entrant
  return frame;
}

// Each exception a processor fault raises in a Windows program goes to the debug console (the first 64 of each program): a program that handles them quietly
// but goes wrong afterwards can then be followed.
// (with the module and offset when the address is inside one; false if it is not)
template <typename Out>
bool put_code_address_to(Out& out, const process::ModuleSet* modules, uint64_t address) {
  out.put_hex(address);
  for (uint64_t i = 0; modules && i < modules->count(); ++i) {
    const process::Module& m = modules->at(i);
    if (address < m.base || address - m.base >= m.size) continue;
    out.puts(" (");
    out.puts(m.name.view());
    out.puts("+");
    out.put_hex(address - m.base);
    out.puts(")");
    return true;
  }
  return false;
}

// The console's calls as an object, for code that writes either straight to the console or into a GatheredText.
struct ConsoleText {
  void puts(StringView text) { console::puts(text); }
  void put_hex(uint64_t v) { console::put_hex(v); }
  void put_dec(int64_t v) { console::put_dec(v); }
};

// Text gathered in memory and printed afterwards, in the console's formats. report() fills one while it holds a program's lock and prints it once the lock is
// let go: the console takes microseconds a character, and a program with many threads would otherwise stand still for as long as its part takes to print.
class GatheredText {
 public:
  explicit GatheredText(allocators::IAllocator& allocator) : text_(allocator) {}
  void puts(StringView text) { complete_ = complete_ && text_.append(text); }
  void put_hex(uint64_t v) {
    char digits[18] = {'0', 'x'};
    for (uint32_t i = 0; i < 16; ++i) digits[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 0xF];
    puts(StringView(digits, sizeof digits));
  }
  void put_dec(int64_t v) { complete_ = complete_ && text_.append_int(v); }
  // Prints what was gathered and empties it. A line at a time: the console's lock is a spin lock, and whoever else has something to say must not spin for
  // the length of a whole program's part.
  void print() {
    StringView rest = text_.view();
    while (!rest.empty()) {
      const uint64_t end = rest.find('\n');
      const uint64_t length = end == StringView::npos ? rest.size() : end + 1;
      console::puts(rest.first(length));
      rest = rest.without_prefix(length);
    }
    if (!complete_) [[unlikely]] console::puts("\n  (out of memory: the rest of this part is missing)\n");
    text_.clear();
    complete_ = true;
  }

 private:
  String text_;
  bool complete_ = true;      // false once an append ran out of memory
};

bool put_code_address(const process::ModuleSet* modules, uint64_t address) {
  ConsoleText out;
  return put_code_address_to(out, modules, address);
}

void log_exception(Task* task, uint32_t code, uint64_t rip, uint64_t address, uint64_t rsp) {
  if (task->exceptions_logged >= 64) return;
  ++task->exceptions_logged;
  const process::ModuleSet* modules = task->program.modules();
  console::puts("user program: exception ");
  console::put_hex(code);
  console::puts(" at ");
  put_code_address(modules, rip);
  console::puts(" address ");
  console::put_hex(address);
  process::AddressSpace& space = task->program.address_space();      // what is mapped there: the region and its neighbour below
  const uint64_t index = space.region_index(address);
  process::AddressSpace::RegionInfo region;
  for (uint64_t i = index > 0 ? index - 1 : 0; i <= index && space.region_at(i, &region); ++i) {
    console::puts(i < index || region.base > address ? "\n    region below/after " : "\n    region ");
    console::put_hex(region.base);
    console::puts("+");
    console::put_hex(region.size);
    console::puts(" prot ");
    console::put_dec(region.protection);
    console::puts(" protect ");
    console::put_hex(region.attributes.protect);
    console::puts(region.attributes.reserved ? " reserved" : "");
    console::puts(region.storage ? " shared" : " private");
    console::puts(region.attributes.type == process::PageAttributes::Mapped ? " view" : region.attributes.type == process::PageAttributes::Image ? " image" : "");
  }
  console::puts("\n");
  process::Process* owner = task->program.process();
  if (modules && owner && owner->files().attached()) {      // a call of a function no library provides (the program may handle the exception and say nothing of it)
    String missing(owner->files().allocator());
    if (modules->describe_missing(rip, &missing)) {
      console::puts("    it called a function that is not there: ");
      console::puts(missing.view());
      console::puts("\n");
      owner->host().missing_function_called(missing.view());      // (the terminal says it when the program ends)
    }
  }
  if (code == 0xC000001Du || code == 0xC0000096u) {      // an instruction the processor refused: the bytes of it, to tell what it was
    uint8_t bytes[8] = {};
    if (process::Process* process = task->program.process(); process && process->read_user(rip, ByteView(bytes))) {
      console::puts("    instruction bytes");
      for (const uint8_t byte : bytes) { console::puts(" "); console::put_hex(byte); }
      console::puts("\n");
    }
  }
  uint8_t raw[1024] = {};      // what may be return addresses: the words on its stack that point into a module
  if (!task->program.address_space().read_privileged(rsp, ByteView(raw, sizeof raw)) && !task->program.address_space().read_privileged(rsp, ByteView(raw, 128))) return;
  uint32_t shown = 0;
  for (uint32_t at = 0; at + 8 <= sizeof raw && shown < 10; at += 8) {
    uint64_t w = 0;
    for (uint32_t k = 0; k < 8; ++k) w |= uint64_t{raw[at + k]} << (8 * k);
    bool inside = false;
    for (uint64_t i = 0; modules && i < modules->count() && !inside; ++i) inside = w > modules->at(i).base && w - modules->at(i).base < modules->at(i).size;
    if (!inside) continue;
    console::puts("    ");
    put_code_address(modules, w);
    console::puts("\n");
    ++shown;
  }
}

// An exception in user mode ends that program only.
Frame* on_user_fault(Frame* frame) {
  // CR2 is read first, with interrupts still off: once they are on, a thread switch can bring another fault to this core, which changes CR2.
  const uint64_t page_fault_address = (frame->vector & 0xFF) == 14 ? read_cr2() : 0;
  Task* task = current_task();
  if (!task) [[unlikely]] panic("fault in user mode on a thread that is not a user program", frame);
  if ((kill_pending(task) || task->program.process()->exited()) && (frame->vector & 0xFF) == 14 && frame->rip == 0) {      // the end on_user_tick() arranged: not a fault of the program's
    if (!task->program.process()->exited()) task->killed = true;
    irq_enable();      // (the frame is of no more use: ending the program and the thread take locks, which may have to be waited for)
    task->program.process()->terminate(task->kill_code);      // (a program that already ended keeps its exit code)
    thread_ends_now(current_user_thread());
    exit_thread();
  }
  if (UserThread* ut = current_user_thread(); ut && ut->redirected && (frame->vector & 0xFF) == 14 && frame->rip == 0) {      // the tick sent it here (see on_user_tick)
    ut->redirected = false;
    frame->rip = ut->saved_rip;
    irq_enable();
    task->mutex.lock();
    bool ends = stop_point(ut, frame);
    if (!ends && task->program.process()->abi() == process::SyscallAbi::Linux) ends = !linux_signals(task->program.process(), frame, nullptr);      // (a signal's default action ended the program)
    if (!ends && task->program.process()->abi() == process::SyscallAbi::Windows && deliver_user_apc(task->program.process(), ut, frame, false, false)) {
      if (!task->sync_tables()) {      // (the frame went onto its stack)
        console::puts("user program: out of memory for page tables\n");
        task->program.process()->terminate(0xFF);
        ends = true;
      } else {
        instrument_user_entry(task->program.process(), frame, false);
      }
    }
    if (ends) {
      task->sync_tables();      // (its stack is gone)
      thread_ends_now(ut);
    }
    task->mutex.unlock();
    if (ends) exit_thread();
    irq_disable();
    return frame;
  }
  // A 64-bit Windows program's GS base is its TEB at all times, as on Windows: loading the GS selector (pop %gs, mov %ax,%gs) sets the base to the descriptor's, 0.
  // A fault while it is not the TEB gets it back and the instruction runs again; the exception dispatcher, which finds the TEB through GS, could not run otherwise.
  if (UserThread* ut = current_user_thread(); ut && ut->start.gs_base != 0 && task->program.process()->abi() == process::SyscallAbi::Windows &&
                                              task->program.process()->arch() == process::UserArch::X86_64) {
    uint32_t low = 0, high = 0;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(kMsrKernelGsBase));      // (the program's GS base waits in KERNEL_GS_BASE while the kernel runs)
    if ((uint64_t{high} << 32 | low) != ut->start.gs_base) {
      wrmsr(kMsrKernelGsBase, ut->start.gs_base);
      current_thread()->user_gs = ut->start.gs_base;
      return frame;
    }
  }
  // A guard page (PAGE_GUARD) gives way on its first access: a stack grows by a page, anything else raises STATUS_GUARD_PAGE_VIOLATION once.
  int guard = 0;
  process::ExceptionInfo guard_info;
  if ((frame->vector & 0xFF) == 14 && task->program.process()->abi() == process::SyscallAbi::Windows) {
    const uint64_t guard_address = page_fault_address;
    uint32_t low = 0, high = 0;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(0xC0000102u));      // (the program's GS base, the TEB, is parked in KERNEL_GS_BASE while we run)
    irq_enable();
    task->mutex.lock();
    const process::windowsabi::GuardResult result = process::windowsabi::guard_fault(*task->program.process(), (uint64_t{high} << 32) | low, guard_address, (frame->error & 2) != 0, &guard_info);
    if (result != process::windowsabi::GuardResult::NotGuard) task->sync_tables();
    task->mutex.unlock();
    irq_disable();
    if (result == process::windowsabi::GuardResult::Retry) return frame;
    if (result == process::windowsabi::GuardResult::Exception) guard = 1;
  }
  // A page the program may use but has no entry for yet: a private page touched for the first time (it gets its memory now), an entry the tables do not have yet
  // because another thread or process is changing this program's memory, or a write to a copy-on-write page of a Windows program (the page gets a copy of its own
  // first). The entry is made and the instruction runs again; a fault at the same place a few times in a row is real.
  if ((frame->vector & 0xFF) == 14 && !(frame->error & 8) && page_fault_address < process::AddressSpace::kUserTop) {
    process::AddressSpace* space = task->program.process()->address_space();
    UserThread* self = current_user_thread();
    if (space && self) {
      const bool write = (frame->error & 2) != 0;
      const uint8_t need = (frame->error & 0x10) ? process::kProtExecute : write ? process::kProtWrite : process::kProtRead;
      const uint64_t page = process::AddressSpace::round_down(page_fault_address);
      bool again = false;
      irq_enable();
      task->mutex.lock();
      if (write && task->program.process()->abi() == process::SyscallAbi::Windows && !space->check(page, 1, process::kProtWrite)) space->break_copy_on_write(page, 1);      // (nothing unless the page is copy-on-write)
      if (space->check(page, 1, need) && space->materialize(page)) {
        const uint64_t had = task->tables.entry_of(page);
        again = task->sync_tables() && task->fault_in(page);
        // (an entry that was already what it is now did not help: the same fault coming back a few times means the program really cannot do this)
        const bool progress = task->tables.entry_of(page) != had;
        if (progress || self->stale_rip != frame->rip || self->stale_address != page_fault_address) { self->stale_rip = frame->rip; self->stale_address = page_fault_address; self->stale_count = 0; }
        if (!progress && ++self->stale_count > 3) again = false;
      }
      task->mutex.unlock();
      irq_disable();
      if (again) return frame;
    }
  }
  // A Windows program gets its exception delivered, to be handled by SEH or C++ code (or to end up in ntdll's last resort); only when that cannot be done is the program stopped.
  process::Process* process = task->program.process();
  if ((frame->vector & 0xFF) == 13 && frame->error == (0x2D << 3 | 2) && process->abi() == process::SyscallAbi::Windows && process->arch() == process::UserArch::X86_64 &&
      process::debug_service_is_silent(frame->rax)) {      // INT 2D, a debug service without an exception (BREAKPOINT_PRINT, ...): it goes on past it
    frame->rip += 3;
    return frame;
  }
  if ((frame->vector & 0xFF) == 17 && process->abi() == process::SyscallAbi::Windows && frame->cs == kSelectorUserCode32) {
    // 32-bit code of a Windows program never sees an alignment fault (WoW64 on Windows clears AC and lets the access happen): the flag goes, the access runs again
    frame->rflags &= ~kFlagsAlign;
    return frame;
  }
  if (process->abi() == process::SyscallAbi::Windows && process->exception_dispatcher() != 0) {
    process::X86Context at, entry;
    frame_to_context(*frame, &at);
    if ((frame->vector & 0xFF) == 1) {      // a debug exception: DR6 says what it was (a hardware breakpoint, single step), and is cleared for the next
      DebugRegisters registers = debug_registers();
      registers.status = take_debug_status();
      set_debug_registers(registers, ~uint64_t{0});      // (the addresses were checked when they were set)
    }
    capture_extended_state(&at);      // (the handlers see the extended registers in the CONTEXT's XSTATE and the breakpoints, and NtContinue puts them back)
    capture_debug_registers(&at);
    process::ExceptionInfo info;
    const uint64_t vector = frame->vector & 0xFF;
    const uint64_t address = vector == 14 ? page_fault_address : 0;
    bool delivered = false;
    irq_enable();      // (the frame is saved) the program's lock may have to be waited for: reading its code and writing on its stack look at its address space
    task->mutex.lock();
    uint8_t code[16];
    size_t code_length = 0;      // (a general-protection fault: the instruction tells what it was. As much of it as can be read: it may end at an unreadable page)
    if (vector == 13 && frame->error == 0) {
      while (code_length < sizeof code && process->read_user(at.rip + code_length, ByteView(code).subview(code_length, 1))) ++code_length;
    }
    const bool code32 = process->arch() == process::UserArch::X86_32;
    if (guard ? (info = guard_info, true) : process::fault_to_exception(vector, frame->error, address, &at, &info, ConstByteView(code).first(code_length), code32)) {
      delivered = process::dispatch_exception(*process, at, info, process->exception_dispatcher(), &entry);
      if (delivered) log_exception(task, info.code, frame->rip, address, frame->rsp);      // (here: reading its stack may have to wait, and its memory may not change meanwhile)
    }
    task->mutex.unlock();
    irq_disable();
    if (delivered) {
      context_to_frame(entry, frame);
      instrument_user_entry(process, frame, false);      // (into KiUserExceptionDispatcher)
      return frame;
    }
  }
  // A Linux program gets the fault as a signal (SIGSEGV, SIGFPE, ...) if it has a handler for it; without one the signal ends it.
  if (process->abi() == process::SyscallAbi::Linux && process->arch() == process::UserArch::X86_64) {
    process::X86Context context;
    frame_to_context(*frame, &context);
    irq_enable();      // (the frame is saved) the program's lock may have to be waited for
    task->mutex.lock();
    const bool entered = process::linuxabi::deliver_fault(*process, &context, frame->vector & 0xFF, frame->error, page_fault_address);
    task->mutex.unlock();
    irq_disable();
    if (entered) {
      context_to_frame(context, frame);
      return frame;
    }
  }
  task->faulted = true;
  task->fault_vector = frame->vector & 0xFF;
  task->fault_rip = frame->rip;
  task->fault_address = page_fault_address;
  console::puts("user program stopped: vector ");
  console::put_hex(task->fault_vector);
  console::puts(" error ");
  console::put_hex(frame->error);
  console::puts(" rip ");
  console::put_hex(frame->rip);
  console::puts(" address ");
  console::put_hex(task->fault_address);
  console::puts(" rsp ");
  console::put_hex(frame->rsp);
  if (const UserThread* self = current_user_thread()) {
    console::puts(" thread ");
    console::put_hex(self->id);
    if (__atomic_load_n(&self->terminate_requested, __ATOMIC_ACQUIRE)) console::puts(" (asked to end)");
  }
  if (task->program.process()->abi() == process::SyscallAbi::Windows && task->program.process()->arch() == process::UserArch::X86_64) {
    uint64_t base = 0, limit = 0;      // (NT_TIB.StackBase and StackLimit: whether the stack had room)
    const uint64_t teb = current_thread()->user_gs;
    irq_enable();      // (reading its memory may have to wait for the program's lock)
    task->mutex.lock();
    const bool read = task->program.process()->read_user_u64(teb + 8, &base) && task->program.process()->read_user_u64(teb + 16, &limit);
    task->mutex.unlock();
    irq_disable();
    if (read) {
      console::puts(" stack ");
      console::put_hex(limit);
      console::puts("..");
      console::put_hex(base);
    }
  }
  console::puts("\n");
  irq_enable();      // the frame is saved; ending the program and the thread take locks (its handles, telling its parent), and has to be able to switch away
  task->program.process()->terminate(128 + static_cast<uint32_t>(task->fault_vector));
  thread_ends_now(current_user_thread());
  exit_thread();
  return frame;
}

// A thread that becomes a thread of the program: sets up its context and "returns" into ring 3 through a frame of the kind an interrupt leaves behind.
void user_main(void* argument) {
  UserThread* ut = static_cast<UserThread*>(argument);
  Task* task = ut->task;
  const process::ThreadStart& start = ut->start;
  Thread* me = current_thread();
  me->user_fs = start.fs_base;
  me->user_gs = start.gs_base;
  // FS as Windows and Linux give it: the 32-bit TEB segment in a Windows program (64-bit ones too: Windows loads it in every thread), null in a Linux one.
  me->user_fs_selector = task->program.process()->abi() == process::SyscallAbi::Windows ? kSelectorUserTeb : 0;
  me->gpu_client = task->program.process()->id();      // (what the thread draws is its process's GPU work: docs/GpuScheduling.md)
  task->mutex.lock();      // (the tables may be rebuilt by another thread right now)
  set_current_user_context(task->tables.root(), ut);
  task->mutex.unlock();
  Frame frame;      // on this stack, which stays untouched until the CPU is in ring 3 (the next entry starts at the top of the stack)
  __asm__ volatile("fxsave %0" : "=m"(frame.fpu));
  frame.r15 = frame.r14 = frame.r13 = frame.r12 = frame.r11 = frame.r10 = frame.r9 = frame.r8 = 0;
  frame.rdi = frame.rsi = frame.rbp = frame.rbx = frame.rax = 0;
  // A 32-bit program starts in the 32-bit code segment. Its arguments are on its stack, where whoever made the thread put them, and in EAX and EBX as a thread of
  // a 32-bit program on Windows has them (the start routine and its parameter); ECX and EDX are zero there.
  const bool narrow = task->program.process()->arch() == process::UserArch::X86_32;
  (narrow ? frame.rax : frame.rcx) = start.argument;
  (narrow ? frame.rbx : frame.rdx) = start.argument2;
  frame.vector = frame.error = 0;
  frame.rip = start.entry;
  frame.cs = narrow ? kSelectorUserCode32 : kSelectorUserCode;
  frame.rflags = kFlagsInterrupt | 2;
  frame.rsp = start.stack_pointer;
  frame.ss = kSelectorUserData;
  if (ut->start_context_set) {      // (registers set before it ran)
    context_to_frame(ut->saved, &frame);
    restore_extended_state(ut->saved);
    restore_debug_registers(ut->saved);
  }
  // A thread that was suspended before it ran (a program made suspended whose main thread was suspended again, by SuspendThread or a debugger's attach, before
  // ResumeThread started it) stops before its first instruction, as on Windows, with these registers as its context.
  if (__atomic_load_n(&ut->suspend_requested, __ATOMIC_ACQUIRE)) {
    task->mutex.lock();
    const bool ends = stop_point(ut, &frame);
    if (ends) {
      task->sync_tables();
      thread_ends_now(ut);
    }
    task->mutex.unlock();
    if (ends) exit_thread();
  }
  enter_thread_initializer(task, &frame);
  irq_disable();
  tcos_resume_frame(&frame);
}

}  // namespace

bool ready() { return g.ready; }

ArrayView<const process::AddressRange> reserved_ranges() { return ArrayView<const process::AddressRange>(g.ranges, g.range_count); }

bool init(allocators::IAllocator& allocator) {
  process::g_process_log = [](const char* text) { console::puts(text); };
  if (g.ready) return true;
  if (!running()) return false;
  uint32_t eax = 0x80000001, ebx, ecx = 0, edx;
  __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
  if (!(edx & (1u << 11))) return false;      // no SYSCALL
  g.allocator = &allocator;
  if (!g.sync && !process::system_objects()) {      // (an emulated program may have made the system-wide objects already: both kinds of program share them)
    void* sync_memory = allocator.allocate(sizeof(SystemSync));
    void* objects_memory = sync_memory ? allocator.allocate(sizeof(process::ObjectManager)) : nullptr;
    if (!objects_memory) [[unlikely]] { if (sync_memory) allocator.deallocate(sync_memory); return false; }
    g.sync = new (sync_memory) SystemSync();
    g.objects = new (objects_memory) process::ObjectManager(*g.sync);
    g.objects->set_allocator(&allocator);
    process::set_system_objects(g.objects);
    process::win32k::install();
  }
  if (!process::image_cache()) {      // the pages of DLLs at their preferred base, shared by every program that maps them
    if (void* cache_memory = allocator.allocate(sizeof(process::ImageCache))) process::set_image_cache(new (cache_memory) process::ImageCache(allocator));
  }
  if (!process::image_file_cache()) {      // the DLL files NtLoadModule reads, for the next process that loads one (512 MiB of them kept while unused)
    if (void* cache_memory = allocator.allocate(sizeof(process::ImageFileCache)))
      process::set_image_file_cache(new (cache_memory) process::ImageFileCache(allocator, uint64_t{512} << 20));
  }
  // Windows programs read the performance counter and the interrupt time from the timestamp counter themselves (the kernel's clock is that counter, on every core).
  if (hardware::tsc_ticks_per_us()) process::set_performance_counter_rate(hardware::tsc_ticks_per_us(), hardware::tsc_origin());
  g.nx = (rdmsr(kMsrEfer) & kEferNxe) != 0;

  const uint64_t used = address_of(tcos_tramp_end) - address_of(tcos_tramp_begin);
  if (address_of(tcos_tramp_syscall) - address_of(tcos_tramp_begin) < 256 * kStubSize || used > 2 * kPageSize) return false;
  g.code_bytes = 2 * kPageSize;
  g.code = static_cast<uint8_t*>(allocator.allocate_aligned(g.code_bytes, kPageSize));
  g.idt = static_cast<Gate*>(allocator.allocate_aligned(256 * sizeof(Gate), kPageSize));
  if (!g.code || !g.idt) return false;
  ByteView(g.code, g.code_bytes).fill(0);
  ByteView(g.code, used).copy_from(ConstByteView(tcos_tramp_begin, used));
  const uint64_t isr = address_of(&tcos_isr_common);
  for (uint32_t i = 0; i < 8; ++i) g.code[address_of(tcos_tramp_isr_slot) - address_of(tcos_tramp_begin) + i] = static_cast<uint8_t>(isr >> (8 * i));
  for (uint32_t v = 0; v < 256; ++v) {
    const uint64_t stub = address_of(g.code) + v * kStubSize;
    Gate& gate = g.idt[v];
    gate.offset_low = static_cast<uint16_t>(stub);
    gate.selector = kSelectorCode;
    gate.ist = 0;
    // present, interrupt gate; ring 0 only except INT3, which a program may execute (a breakpoint), and INT 2E, a 32-bit Windows program's system call
    gate.type_attributes = v == 3 || v == kVectorSyscall32 ? 0xEE : 0x8E;
    gate.offset_middle = static_cast<uint16_t>(stub >> 16);
    gate.offset_high = static_cast<uint32_t>(stub >> 32);
    gate.reserved = 0;
  }
  g.ranges[g.range_count++] = {address_of(g.code), g.code_bytes};
  g.ranges[g.range_count++] = {address_of(g.idt), kPageSize};
  set_interrupt_handler(kVectorSyscall, on_syscall, nullptr);
  set_interrupt_handler(kVectorSyscall32, on_syscall, nullptr);
  set_user_fault_handler(on_user_fault);
  set_user_tick_hook(on_user_tick);

  // Every online core loads its own tables, from a thread pinned to it.
  uint32_t expected = 0;
  Thread* loaders[128] = {};
  for (uint32_t core = 0; core < core_count() && core < 128; ++core) {
    CoreInfo info;
    if (!core_info(core, &info) || !info.online) continue;
    if (g.range_count >= kMaxRanges) [[unlikely]] return false;
    g.ranges[g.range_count++] = {core_page(core), kPageSize};
    loaders[core] = kernel::spawn(load_core, reinterpret_cast<void*>(static_cast<uint64_t>(core)), "usermode-init", static_cast<int32_t>(core));
    if (!loaders[core]) return false;
    ++expected;
  }
  for (Thread* loader : loaders) if (loader) join(loader);
  g.ready = g.cores_loaded == expected && expected != 0;
  return g.ready;
}

namespace {
// The running programs. A task joins the list when it has started and leaves it in its destructor, so a snapshot (which holds the lock) never sees a destroyed one.
// Lock order: a program's own lock comes before the registry's (a system call holds its program's lock, and ending a child takes the registry's), so nothing
// waits for a program's lock while it holds the registry's: the program is pinned, the registry let go, and then its lock taken.
Mutex g_tasks_mutex;
Task* g_tasks = nullptr;

void unpin(Task* task) { __atomic_sub_fetch(&task->pins, 1u, __ATOMIC_ACQ_REL); }

// Pins the programs `keep` accepts (under the registry's lock: they cannot be destroyed until unpinned), up to the capacity of `out`.
template <typename Keep>
uint32_t pin_tasks(ArrayView<Task*> out, Keep keep) {
  uint32_t n = 0;
  ScopedMutex registry(g_tasks_mutex);
  for (Task* task = g_tasks; task && n < out.size(); task = task->all_next) {
    if (!keep(*task)) continue;
    __atomic_add_fetch(&task->pins, 1u, __ATOMIC_ACQ_REL);
    out[n++] = task;
  }
  return n;
}

// The program with this id, pinned (unpin it), or null.
Task* pin_task(uint64_t pid) {
  Task* found[1] = {};
  pin_tasks(ArrayView<Task*>(found, 1), [pid](Task& t) { return t.program.loaded() && t.program.process()->id() == pid; });
  return found[0];
}
}  // namespace

void Task::set_name(StringView text) {
  uint32_t i = 0;
  for (; i + 1 < sizeof name && i < text.size(); ++i) name[i] = text[i];
  name[i] = 0;
}

Task::~Task() {
  if (registered) {
    {
      ScopedMutex hold(g_tasks_mutex);
      for (Task** link = &g_tasks; *link; link = &(*link)->all_next)
        if (*link == this) {
          *link = all_next;
          break;
        }
    }
    while (__atomic_load_n(&pins, __ATOMIC_ACQUIRE) != 0) sleep_ms(1);      // (whoever found it before it left the list finishes with it)
  }
  reap_children(true);
  while (threads) {
    UserThread* next = threads->next;
    threads->~UserThread();
    allocator_.deallocate(threads);
    threads = next;
  }
}

bool Task::wait(uint64_t timeout_ns) {
  const uint64_t us = timeout_ns == ~uint64_t{0} ? 0 : (timeout_ns + 999) / 1000;
  return changed.wait(mutex, us == 0 && timeout_ns != ~uint64_t{0} ? 1 : us);
}

bool Task::interrupted() {
  if (kill_pending(this) || program.process()->exited()) return true;      // (also true when the job was ended)
  UserThread* u = current_user_thread();
  return u && __atomic_load_n(&u->terminate_requested, __ATOMIC_ACQUIRE);      // (a thread told to end stops waiting)
}

UserThread* Task::find_thread(uint64_t id) {
  for (UserThread* t = threads; t; t = t->next) if (t->id == id) return t;
  return nullptr;
}
void Task::request_suspend(uint64_t id) {
  if (UserThread* t = find_thread(id)) __atomic_store_n(&t->suspend_requested, true, __ATOMIC_RELEASE);
}
void Task::request_resume(uint64_t id) {
  if (UserThread* t = find_thread(id)) __atomic_store_n(&t->suspend_requested, false, __ATOMIC_RELEASE);
  changed.notify_all();
}
bool Task::park_wanted() {
  UserThread* ut = current_user_thread();
  return ut && ut->task == this && ut->syscall_frame && __atomic_load_n(&ut->suspend_requested, __ATOMIC_ACQUIRE);
}
int Task::park_point() {
  UserThread* ut = current_user_thread();
  if (!ut || ut->task != this || !ut->syscall_frame || !__atomic_load_n(&ut->suspend_requested, __ATOMIC_ACQUIRE)) return 0;
  return stop_point(ut, ut->syscall_frame) ? 2 : 1;
}
bool Task::is_parked(uint64_t id) {
  UserThread* t = find_thread(id);
  return t && t->parked;
}
bool Task::in_system_call(uint64_t id) {
  UserThread* t = find_thread(id);
  return t && t->spawned && t->parked && t->in_call;
}
bool Task::get_context(uint64_t id, process::X86Context* out) {
  UserThread* t = find_thread(id);
  if (!t) return false;
  if (t == current_user_thread() && t->syscall_frame) {      // the caller's own: its registers at the system call (as Windows gives them from the trap frame)
    frame_to_context(*t->syscall_frame, out);
    capture_extended_state(out);
    capture_debug_registers(out);
    return true;
  }
  if (!t->spawned) {      // it has not run yet: its registers are the ones it will start with
    if (t->start_context_set) { *out = t->saved; return true; }
    *out = process::X86Context();
    const bool narrow = program.process()->arch() == process::UserArch::X86_32;      // (the registers it starts with: see the start of a thread)
    // Interrupts on. A 64-bit thread that has not run is reported with 0x200, as x64 Windows gives it; a 32-bit one with bit 1 (always set) as well, as WoW64 gives it.
    out->rflags = narrow ? 0x202 : 0x200;
    out->xstate_present = extended_components();      // (its extended registers start in their initial state)
    out->fpu[0] = 0x7F; out->fpu[1] = 0x02;      // the x87 control word, 0x27F
    out->fpu[24] = 0x80; out->fpu[25] = 0x1F;    // MXCSR, 0x1F80
    out->rip = t->start.entry;
    out->gpr[process::X86Context::kRsp] = t->start.stack_pointer;
    out->gpr[narrow ? process::X86Context::kRax : process::X86Context::kRcx] = t->start.argument;
    out->gpr[narrow ? process::X86Context::kRbx : process::X86Context::kRdx] = t->start.argument2;
    return true;
  }
  if (!t->parked) return false;
  *out = t->saved;
  return true;
}
bool Task::set_context(uint64_t id, const process::X86Context& context) {
  UserThread* t = find_thread(id);
  if (!t) return false;
  if (t == current_user_thread() && t->syscall_frame) {      // the caller's own: it returns from the system call with them (RAX then takes the call's status)
    context_to_frame(context, t->syscall_frame);
    restore_extended_state(context);
    restore_debug_registers(context);
    return true;
  }
  if (!t->spawned) {
    t->start.entry = context.rip;
    t->start.stack_pointer = context.gpr[process::X86Context::kRsp];
    const bool narrow = program.process()->arch() == process::UserArch::X86_32;
    t->start.argument = context.gpr[narrow ? process::X86Context::kRax : process::X86Context::kRcx];
    t->start.argument2 = context.gpr[narrow ? process::X86Context::kRbx : process::X86Context::kRdx];
    t->saved = context;      // (all of them: the thread starts with exactly these)
    t->start_context_set = true;
    return true;
  }
  if (!t->parked) return false;
  t->saved = context;
  t->context_dirty = true;
  return true;
}
void Task::request_terminate(uint64_t id, uint32_t code) {
  UserThread* t = find_thread(id);
  if (!t) return;
  t->terminate_code = code;
  __atomic_store_n(&t->terminate_requested, true, __ATOMIC_RELEASE);
  changed.notify_all();      // (a parked thread wakes to end)
}

uint64_t Task::current_thread_id() {
  UserThread* u = current_user_thread();
  return u ? u->id : 0;
}

UserThread* Task::add_thread(const process::ThreadStart& start) {
  void* memory = allocator_.allocate(sizeof(UserThread));
  if (!memory) [[unlikely]] return nullptr;
  UserThread* t = new (memory) UserThread();
  t->task = this;
  t->core_mask = process_mask;
  t->id = start.id;
  t->start = start;
  t->next = threads;
  threads = t;
  return t;
}

constexpr uint32_t kUserThreadKernelStack = 256 * 1024;

bool Task::launch(UserThread* t, uint32_t stack_bytes) {
  program.finish_loading();      // (a process created suspended gets its imports and loader list when its first thread starts)
  __atomic_add_fetch(&running_threads, 1, __ATOMIC_ACQ_REL);      // (before the thread can run and end)
  t->thread = kernel::spawn(user_main, t, "user-thread", -1, -1, stack_bytes);
  t->spawned = t->thread != nullptr;
  if (!t->spawned) __atomic_sub_fetch(&running_threads, 1, __ATOMIC_ACQ_REL);
  if (t->spawned && t->core_mask != ~uint64_t{0}) set_thread_core_mask(t->thread, t->core_mask);
  if (t->spawned && t->priority != kernel::kDefaultPriority) kernel::set_thread_priority(t->thread, t->priority);
  return t->spawned;
}

namespace {
MemorySource g_memory_source = nullptr;
void* g_memory_context = nullptr;
}  // namespace

void set_memory_source(MemorySource source, void* context) {
  g_memory_source = source;
  g_memory_context = context;
}

uint32_t Task::processor_count() {
  const uint64_t online = online_core_mask();
  uint32_t n = 0;
  for (uint64_t m = online; m; m &= m - 1) ++n;
  return n ? n : 1;
}

void Task::memory_status(uint64_t* total_bytes, uint64_t* free_bytes) {
  *total_bytes = *free_bytes = 0;
  if (g_memory_source) g_memory_source(g_memory_context, total_bytes, free_bytes);
}

bool Task::set_priority(uint64_t thread_id, int32_t absolute_priority) {
  if (absolute_priority < 0) absolute_priority = 0;
  if (absolute_priority > kernel::kPriorityLevels - 1) absolute_priority = kernel::kPriorityLevels - 1;
  UserThread* t = find_thread(thread_id);
  if (!t) return false;
  t->priority = static_cast<uint8_t>(absolute_priority);
  if (t->spawned && t->thread && !t->joined && !t->finished) kernel::set_thread_priority(t->thread, t->priority);
  return true;
}

void Task::flush_write_buffers() {
  CoreMask all;
  const uint64_t online = online_core_mask();
  for (uint32_t i = 0; i < 64; ++i) if ((online >> i) & 1) all.add(i);
  wait_for_kernel_entry(all);      // (an interrupt drains the store buffer of the core it lands on)
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

bool Task::set_affinity(uint64_t thread_id, uint64_t mask) {
  const uint64_t online = online_core_mask();
  if (thread_id == ~uint64_t{0}) {      // the mask new threads get, with the threads there are left alone
    if (!(mask & online)) return false;
    process_mask = mask;
    return true;
  }
  if (thread_id == 0) {      // the process's mask (as Windows: only processors that exist, at least one): every thread takes it, a mask of its own included
    if (mask == 0 || (mask & ~online) != 0) [[unlikely]] return false;
    process_mask = mask;
    Thread* const caller = current_thread();
    bool caller_is_ours = false;
    for (UserThread* t = threads; t; t = t->next) {
      caller_is_ours |= t->thread == caller;
      t->core_mask = mask;
      t->affinity_explicit = false;
      if (t->spawned && t->thread && !t->joined && !t->finished) set_thread_core_mask(t->thread, t->core_mask);
    }
    if (caller_is_ours) move_to_allowed_core();      // (the caller is one of them: it leaves a core it may no longer use before this returns)
    return true;
  }
  UserThread* t = find_thread(thread_id);
  if (!t) return false;
  if (mask == 0) {      // no mask: back to following the process's
    t->core_mask = process_mask;
    t->affinity_explicit = false;
  } else {      // a thread runs only where its process may: the mask is what it shares with the process's, and has to share something
    const uint64_t allowed = mask & process_mask & online;
    if (allowed == 0) [[unlikely]] return false;
    t->core_mask = allowed;
    t->affinity_explicit = true;
  }
  if (t->spawned && t->thread && !t->joined && !t->finished) {
    set_thread_core_mask(t->thread, t->core_mask);
    if (t->thread == current_thread()) move_to_allowed_core();      // (the calling thread is on an allowed core when this returns, as on Windows and Linux)
  }
  return true;
}

uint64_t Task::affinity(uint64_t thread_id) {
  uint64_t mask = process_mask;
  if (thread_id != 0) {
    UserThread* t = find_thread(thread_id);
    if (t) mask = t->core_mask;
  }
  return mask & online_core_mask();
}

bool Task::cpu_time(uint64_t thread_id, uint64_t* hundred_ns) {
  const uint64_t hz = tick_rate() ? tick_rate() : 1;
  uint64_t ticks = 0;
  if (thread_id == 0) {
    ticks = retired_ticks;
    for (const UserThread* t = threads; t; t = t->next) if (t->spawned && !t->joined && t->thread) ticks += t->thread->cpu_ticks;
  } else {
    const UserThread* t = find_thread(thread_id);
    if (!t) return false;
    if (t->spawned && !t->joined && t->thread) ticks = t->thread->cpu_ticks;
  }
  *hundred_ns = ticks * (10000000ull / hz);
  return true;
}

uint32_t Task::current_processor() { return current_core(); }

bool Task::process_exists(uint64_t pid) {
  ScopedMutex registry(g_tasks_mutex);
  for (const Task* task = g_tasks; task; task = task->all_next) if (task->program.loaded() && task->program.process()->id() == pid && !task->program.process()->exited()) return true;
  return false;
}

uint32_t Task::list_processes(ProcessEntry* out, uint32_t capacity) {
  ProcessInfo info[64];
  // (a system call holds this program's lock, and the snapshot takes every program's lock, this one's too: let go of it meanwhile)
  mutex.unlock();
  const uint32_t n = process_snapshot(info, capacity < 64 ? capacity : 64);
  mutex.lock();
  for (uint32_t i = 0; i < n; ++i) {
    out[i] = ProcessEntry();
    out[i].pid = info[i].id;
    out[i].parent = info[i].parent_id;
    out[i].threads = info[i].threads;
    out[i].memory_bytes = info[i].memory_bytes;
    out[i].create_time = info[i].create_time;
    __builtin_memcpy(out[i].name, info[i].name, sizeof out[i].name);
  }
  return n;
}

uint32_t Task::remote_operation(uint64_t pid, RemoteOp& op) {
  mutex.unlock();      // (the other program's lock is taken, and the lock of this one must not be held meanwhile: two programs working on each other would wait for each other)
  const uint32_t status = usermode::remote_operation(pid, op);
  mutex.lock();
  return status;
}

uint32_t Task::list_threads(uint64_t pid, ThreadEntry* out, uint32_t capacity) {
  mutex.unlock();      // (see list_processes)
  const uint32_t n = usermode::thread_snapshot(pid, out, capacity);
  mutex.lock();
  return n;
}

// (main.cpp: where the firmware loaded the kernel, how big the image is and what its PE header says; weak, for the builds whose start code does not record them)
extern "C" uint64_t g_image_base __attribute__((weak));
extern "C" uint64_t g_image_size __attribute__((weak));
extern "C" uint64_t g_image_default_base __attribute__((weak));
extern "C" uint32_t g_image_checksum __attribute__((weak));
extern "C" uint32_t g_image_timestamp __attribute__((weak));

bool Task::kernel_image(KernelImage* out) {
  if (&g_image_base == nullptr || &g_image_size == nullptr || g_image_base == 0 || g_image_size == 0) [[unlikely]] return false;
  *out = KernelImage();
  out->base = g_image_base;
  out->size = g_image_size;
  if (&g_image_default_base != nullptr) out->default_base = g_image_default_base;
  if (&g_image_checksum != nullptr) out->checksum = g_image_checksum;
  if (&g_image_timestamp != nullptr) out->timestamp = g_image_timestamp;
  return true;
}

bool Task::processor_times(uint32_t index, uint64_t* idle, uint64_t* busy) {
  *idle = *busy = 0;
  const uint64_t online = online_core_mask();
  uint32_t seen = 0;
  for (uint32_t core = 0; core < 64; ++core) {
    if (!((online >> core) & 1)) continue;
    if (seen++ != index) continue;
    kernel::CoreInfo info;
    if (!kernel::core_info(core, &info)) [[unlikely]] return false;
    const uint64_t hundred_ns_per_tick = 10000000ull / (tick_rate() ? tick_rate() : 1);
    *idle = info.idle_ticks * hundred_ns_per_tick;
    *busy = info.busy_ticks * hundred_ns_per_tick;
    return true;
  }
  return false;
}

uint32_t Task::list_modules(uint64_t pid, ModuleEntry* out, uint32_t capacity) {
  mutex.unlock();
  const uint32_t n = usermode::module_snapshot(pid, out, capacity);
  mutex.lock();
  return n;
}

bool Task::sync_tables() {
  // The program's threads run side by side on every core, each on the page tables it was given. The tables are changed in place, only where the memory layout
  // changed; when an entry a core may have cached went away or lost a permission (or the tables were made anew), every core running a thread of the program is
  // interrupted, and only after all of them went through the kernel (which reloads CR3: the TLB goes with it) is the memory that was let go of given back.
  process::AddressSpace& space = program.address_space();
  const uint64_t before = tables.root();
  bool flush = false;
  if (!tables.sync(space, true, &flush)) return false;
  const uint64_t root = tables.root();
  if (root == before && !flush && !space.has_retired()) return true;
  CoreMask others;
  for (UserThread* t = threads; t; t = t->next) {
    if (!t->spawned || !t->thread || t->joined || t->finished) continue;
    const int32_t core = set_thread_user_cr3(t->thread, root);      // (also says where the thread runs right now)
    if (core >= 0) others.add(static_cast<uint32_t>(core));
  }
  bool answered = true;
  if (!others.empty()) answered = wait_for_kernel_entry(others);
  if (answered) {
    tables.release_previous();
    space.reclaim();
  } else {
    console::puts("user program: a core did not give up the old page tables\n");      // (the old tables and memory are kept until the next change)
  }
  return true;
}

bool Task::fault_in(uint64_t page) {
  bool flush = false;
  if (!tables.update(program.address_space(), page, page + process::AddressSpace::kPageSize, &flush)) return false;
  if (!flush) return true;
  CoreMask others;      // (an entry was there and allowed less: the cores that may have it cached forget it)
  for (UserThread* t = threads; t; t = t->next) {
    if (!t->spawned || !t->thread || t->joined || t->finished) continue;
    const int32_t core = set_thread_user_cr3(t->thread, tables.root());
    if (core >= 0) others.add(static_cast<uint32_t>(core));
  }
  if (!others.empty()) wait_for_kernel_entry(others);
  return true;
}

bool Task::start_thread(const process::ThreadStart& start, bool suspended) {
  UserThread* t = add_thread(start);
  if (!t) return false;
  if (!sync_tables()) return false;      // the new thread's stack and TEB are in the tables before it runs
  return suspended || launch(t, kUserThreadKernelStack);
}

bool Task::start_linux_thread(const Frame& frame, const process::Process::LinuxThreadState::CloneRequest& clone) {
  // The new thread is a copy of the calling one right after the call: every register (glibc's clone3 keeps the function and its argument in registers),
  // 0 as the call's result, the stack it was given, and its own thread pointer when CLONE_SETTLS asked for one.
  Thread* me = current_thread();
  process::ThreadStart start;
  start.id = clone.tid;
  start.entry = frame.rip;
  start.stack_pointer = clone.stack ? clone.stack : frame.rsp;
  start.fs_base = clone.set_tls ? clone.tls : (me ? me->user_fs : 0);
  start.gs_base = me ? me->user_gs : 0;
  UserThread* t = add_thread(start);
  bool started = false;
  if (t) {
    frame_to_context(frame, &t->saved);
    t->saved.gpr[process::X86Context::kRax] = 0;
    t->saved.gpr[process::X86Context::kRsp] = start.stack_pointer;
    t->start_context_set = true;
    started = sync_tables() && launch(t, kUserThreadKernelStack);
  }
  if (!started)      // no thread after all: the table entry the call made goes back
    for (process::Process::LinuxThreadState::Thread& lt : program.process()->linux_threads().threads)
      if (lt.used && lt.tid == clone.tid) { lt.used = false; lt.clear_child_tid = 0; }
  return started;
}

bool Task::resume_thread(uint64_t id) {
  for (UserThread* t = threads; t; t = t->next) {
    if (t->id != id) continue;
    return t->spawned || launch(t, kUserThreadKernelStack);
  }
  return false;
}

// A program started by CreateProcess: its own Task, run on its own CPU threads, sharing the files, the libraries and the console of the program that started it.
struct Task::Child {
  UniquePointer<process::UserProgram> program;
  UniquePointer<Task> task;
  uint64_t pid = 0;
  bool started = true;
  bool busy = false;      // (orphans) one reaper is looking at it
  allocators::IAllocator* owner = nullptr;      // where the record came from (an orphan is freed by whoever reaps it)
  Child* next = nullptr;
};

// The programs whose parent has ended. They go on (as on Windows): whoever starts a program next frees the ones that have ended since, and anyone may still terminate or
// resume them by id.
namespace {
Mutex g_orphans_mutex;
Task::Child* g_orphans = nullptr;
}  // namespace

static void destroy_child(Task::Child* c) {
  allocators::IAllocator* owner = c->owner;
  c->~Child();
  owner->deallocate(c);
}

static void reap_orphans() {
  constexpr uint32_t kBatch = 16;
  Task::Child* batch[kBatch];
  uint32_t count = 0;
  {
    ScopedMutex hold(g_orphans_mutex);
    // Only an orphan that never ran, or whose threads have all reached their end, can be reaped. One still running is left alone without taking its lock:
    // the caller holds its own program's lock and may be that orphan (a program whose parent has ended starting a child of its own: Heaven's launcher,
    // started by `cmd /c heaven.bat`), or another orphan doing the same may hold its lock and wait for the caller's.
    for (Task::Child* o = g_orphans; o && count < kBatch; o = o->next) {
      if (o->busy || (o->started && __atomic_load_n(&o->task->running_threads, __ATOMIC_ACQUIRE) != 0)) continue;
      o->busy = true;
      batch[count++] = o;
    }
  }
  for (uint32_t i = 0; i < count; ++i) {
    Task::Child* c = batch[i];
    uint32_t code = 0;
    const bool finished = c->started ? usermode::wait(*c->task, &code, 1) : c->task->program.process()->exited();
    {
      ScopedMutex hold(g_orphans_mutex);
      if (!finished) c->busy = false;
      else for (Task::Child** link = &g_orphans; *link; link = &(*link)->next) if (*link == c) { *link = c->next; break; }
    }
    if (finished) {
      if (process::ObjectManager* objects = process::system_objects()) objects->process_exited(c->pid, c->task->program.process()->exit_code());
      destroy_child(c);
    }
  }
}

static bool terminate_child(Task::Child* c, uint32_t code);

bool descendants_running(const process::IProcessHost& host) {
  reap_orphans();
  ScopedMutex hold(g_orphans_mutex);
  for (const Task::Child* o = g_orphans; o; o = o->next)
    if (&o->program->host() == &host) return true;
  return false;
}

void terminate_descendants(const process::IProcessHost& host, uint32_t exit_code) {
  ScopedMutex hold(g_orphans_mutex);
  for (Task::Child* o = g_orphans; o; o = o->next)
    if (&o->program->host() == &host) (void)terminate_child(o, exit_code);
}

// (an id that a program still has, ended or not: its objects and records may still name it)
static bool process_id_in_use(uint64_t pid) {
  ScopedMutex registry(g_tasks_mutex);
  for (const Task* task = g_tasks; task; task = task->all_next) if (task->program.loaded() && task->program.process()->id() == pid) return true;
  return false;
}

uint64_t allocate_process_id() { return process::allocate_process_id(process_id_in_use); }
uint64_t Task::allocate_process_id() { return usermode::allocate_process_id(); }

uint32_t Task::spawn_process(const process::ChildSpec& spec) {
  constexpr uint32_t kNoMemory = 0xC0000017u, kInvalidImage = 0xC000007Bu, kNoResources = 0xC000009Au;
  reap_children(false);
  reap_orphans();
  const process::SyscallAbi abi = process::abi_for_executable(exe::identify_executable(spec.image.at_most(exe::kIdentifyBytes)));
  if (abi == process::SyscallAbi::None) return kInvalidImage;
  void* memory = allocator_.allocate(sizeof(Child));
  if (!memory) return kNoMemory;
  Child* child = new (memory) Child();
  child->owner = &allocator_;
  auto discard = [&]() { child->~Child(); allocator_.deallocate(child); };
  child->pid = spec.pid;
  child->program = UniquePointer<process::UserProgram>::make(allocator_, allocator_, spec.pid, program.host());
  if (!child->program) { discard(); return kNoMemory; }
  process::UserProgram& p = *child->program;
  p.address_space().set_reserved(reserved_ranges());
  p.set_file_system(program.file_system());
  if (abi == process::SyscallAbi::Windows) {
    // A program in the same folder shares its parent's DLL search (and the libraries it has read: Chrome starts dozens of itself). One elsewhere searches its own
    // folder and the private assemblies its manifest names, as on Windows (a launcher starting chrome.exe, which finds chrome_elf.dll through its manifest).
    auto folder = [](StringView path) { const uint64_t slash = path.rfind('/'); return slash == StringView::npos ? StringView() : path.first(slash); };
    if (!spec.program_file.empty() && !folder(spec.program_file).equals_ignore_case(folder(program.program_file()))) {
      auto own = SharedPointer<process::FileLibraryProvider>::make(allocator_, allocator_, program.file_system());
      if (!own || !own->add_program(spec.program_file, spec.image)) { discard(); return kNoMemory; }
      p.set_library_provider(own);
    } else {
      p.share_library_provider(program);
    }
    p.set_program_file(spec.program_file.empty() ? program.program_file() : spec.program_file);
  }
  p.set_working_directory(spec.working_directory);
  p.set_processor_count(processor_count());
  p.defer_loading(spec.suspended);
  p.set_command_line(spec.command_line);
  p.set_startup(spec.startup);
  if (!spec.executable_path.empty()) p.set_executable_path(spec.executable_path);
  // argv: the program's name, then (for a Linux program) the words of the command line; or exactly what execve was given
  StringView argv[32];
  uint32_t argc = 0;
  argv[argc++] = spec.image_path;
  if (!spec.arguments.empty()) {
    argc = 0;
  } else if (abi != process::SyscallAbi::Windows) {
    StringView rest = spec.command_line;
    bool first_word = true;
    while (argc < 32) {
      while (!rest.empty() && rest[0] == ' ') rest = rest.without_prefix(1);
      if (rest.empty()) break;
      uint64_t end = rest.find(' ');
      if (end == StringView::npos) end = rest.size();
      if (!first_word) argv[argc++] = rest.first(end);
      first_word = false;
      rest = rest.without_prefix(end);
    }
  }
  uint8_t random[16];
  uint64_t t = hardware::read_tsc() ^ (spec.pid * 0x9E3779B97F4A7C15ull);
  for (uint8_t& b : random) {
    t = t * 6364136223846793005ull + 1442695040888963407ull;
    b = static_cast<uint8_t>(t >> 56);
  }
  const ArrayView<const StringView> arguments = spec.arguments.empty() ? ArrayView<const StringView>(argv, argc) : spec.arguments;
  const process::LoadStatus loaded = p.load(spec.image, arguments, spec.environment, ConstByteView(random, sizeof(random)));
  if (loaded != process::LoadStatus::Ok) {
    // (why: the loader's detail, as the kernel log has it for the first program)
    console::puts("process: ");
    console::puts(spec.program_file);
    console::puts(" not started: ");
    console::puts(p.load_detail().empty() ? StringView(loaded == process::LoadStatus::OutOfMemory ? "out of memory" : "not a program it can run") : p.load_detail());
    console::puts("\n");
    discard();
    return loaded == process::LoadStatus::OutOfMemory ? kNoMemory : kInvalidImage;
  }
  auto count_use = [](process::DescriptorKind kind, uint64_t token) { process::descriptor_token_add(kind, token); };      // the child's table holds one more use of what the parent's does

  if (spec.linux_exec) {
    p.process()->files().inherit_for_exec(program.process()->files(), count_use);
  } else if (spec.inherit_handles) {
    p.process()->files().inherit_from(program.process()->files(), count_use, spec.inherit_list, spec.inherit_list_count, spec.restrict_inherit);
  }
  for (uint32_t i = 0; i < 3; ++i) {      // the standard handles that are copied into the child (a console child whose parent did not let it inherit)
    if (!spec.copy_std[i] || spec.std_handles[i] == 0 || spec.std_handles[i] % 4 != 0) continue;
    const uint64_t slot = spec.std_handles[i] / 4 - 1;
    if (slot < process::ProcessFiles::kMaxDescriptors) p.process()->files().adopt_from(program.process()->files(), slot, count_use);
  }
  if (spec.use_std_handles) p.set_standard_handles(spec.std_handles);
  for (uint32_t i = 0; i < 3; ++i) if (spec.console_std[i]) p.process()->files().set_handle_flags(i, true, false);      // (a pseudo console's handles can be inherited)
  if (p.process()) p.process()->set_parent_id(program.process()->id());
  child->task = usermode::spawn(p, allocator_, "program", spec.suspended);
  if (!child->task) { discard(); return kNoResources; }
  child->started = !spec.suspended;
  child->task->parent_id = program.process()->id();
  {      // the name the process list shows: the program's file name
    StringView base = spec.image_path;
    for (uint64_t i = 0; i < base.size(); ++i) if (base[i] == '\\' || base[i] == '/') { base = base.without_prefix(i + 1); i = static_cast<uint64_t>(-1); }
    child->task->set_name(base);
  }
  child->next = children;
  children = child;
  return 0;
}

bool Task::start_fork(const Frame& frame, const process::LinuxProcessState::ForkRequest& request) {
  reap_children(false);
  reap_orphans();
  void* memory = allocator_.allocate(sizeof(Child));
  if (!memory) [[unlikely]] return false;
  Child* child = new (memory) Child();
  child->owner = &allocator_;
  auto discard = [&]() { child->~Child(); allocator_.deallocate(child); };
  child->pid = request.pid;
  child->program = UniquePointer<process::UserProgram>::make(allocator_, allocator_, request.pid, program.host());
  if (!child->program) { discard(); return false; }
  process::UserProgram& p = *child->program;
  p.address_space().set_reserved(reserved_ranges());
  const Thread* me = current_thread();
  if (!p.fork_from(program, request, me ? me->user_fs : 0)) { discard(); return false; }
  // Its first thread is made but not started: it gets the caller's registers as they are at the end of the call, 0 as the result, and its own stack if one was given.
  child->task = usermode::spawn(p, allocator_, name, true);
  UserThread* first = child->task ? child->task->first_thread : nullptr;
  if (!first) { discard(); return false; }
  frame_to_context(frame, &first->saved);
  first->saved.gpr[process::X86Context::kRax] = 0;
  if (request.stack != 0) first->saved.gpr[process::X86Context::kRsp] = request.stack;
  first->start_context_set = true;
  child->task->parent_id = program.process()->id();
  child->task->process_mask = process_mask;
  if (!child->task->start_first_thread()) [[unlikely]] { discard(); return false; }
  child->started = true;
  child->next = children;
  children = child;
  return true;
}

static bool terminate_child(Task::Child* c, uint32_t code) {
  if (c->task->program.process()->exited()) return false;
  if (!c->started) {      // it never ran: there is no thread to stop
    c->task->kill_code = code;
    c->task->killed = true;
    c->task->program.process()->terminate(code);
    c->task->program.process()->release_handles();
    return true;
  }
  request_kill(*c->task, code);
  c->program->host().wake_blocked();
  return true;
}

static bool resume_child(Task::Child* c) {
  if (c->started) return false;
  c->started = true;
  return c->task->start_first_thread();
}

// Does `action` to the child with this id wherever it is: among the programs this one started, those whose parent has ended, or those another program started (the
// program may be asked about by anyone who knows its id). The bool says whether there was one.
template <typename Action>
static bool with_child(Task& self, uint64_t pid, Action action) {
  for (Task::Child* c = self.children; c; c = c->next) if (c->pid == pid) return action(c);
  {
    ScopedMutex hold(g_orphans_mutex);
    for (Task::Child* c = g_orphans; c; c = c->next) if (c->pid == pid) return action(c);
  }
  bool found = false, result = false;
  self.mutex.unlock();      // (another program's lock is taken, and no lock of this one may be held meanwhile: see remote_operation)
  Task* pinned[256];
  const uint32_t n = pin_tasks(ArrayView<Task*>(pinned, 256), [&self](Task& t) { return &t != &self; });
  for (uint32_t i = 0; i < n; ++i) {
    if (!found) {
      ScopedMutex hold(pinned[i]->mutex);
      for (Task::Child* c = pinned[i]->children; c; c = c->next) if (c->pid == pid) { found = true; result = action(c); break; }
    }
    unpin(pinned[i]);
  }
  self.mutex.lock();
  return found && result;
}

uint32_t Task::spawn_process_for(uint64_t parent_pid, const process::ChildSpec& spec) {
  if (parent_pid == program.process()->id()) return spawn_process(spec);
  mutex.unlock();      // (another program's lock is taken, and no lock of this one may be held meanwhile: see remote_operation)
  Task* target = pin_task(parent_pid);
  uint32_t status = 0xC000000Bu;      // STATUS_INVALID_CID
  if (target) {
    if (target != this) {
      ScopedMutex hold(target->mutex);
      if (!target->program.process()->exited()) status = target->spawn_process(spec);
    }
    unpin(target);
  }
  mutex.lock();
  return status;
}

bool Task::terminate_process(uint64_t pid, uint32_t code) {
  return with_child(*this, pid, [&](Child* c) { return terminate_child(c, code); });
}

bool Task::resume_process(uint64_t pid) {
  return with_child(*this, pid, [&](Child* c) { return resume_child(c); });
}

bool Task::query_child(uint64_t pid, bool* exited, uint32_t* code) {
  for (Child* c = children; c; c = c->next) {
    if (c->pid != pid) continue;
    process::Process* child = c->task->program.process();
    *exited = child->exited();
    *code = child->exit_code();
    return true;
  }
  return false;
}

bool Task::send_signal(uint64_t pid, uint32_t signal) {
  Task* target = pin_task(pid);
  if (!target) return false;
  process::Process* other = target->program.process();
  const bool linux = other && other->abi() == process::SyscallAbi::Linux && !other->exited();
  if (linux) other->post_linux_signal(signal);      // (it acts on it itself: at its next system call or timer tick, or as soon as what it waits in looks again)
  unpin(target);
  return linux;
}

uint32_t Task::child_exit_signal(uint64_t pid) {
  for (Child* c = children; c; c = c->next)
    if (c->pid == pid) return c->task->program.process()->linux_state().exit_signal;
  return 0;
}

bool Task::process_not_started(uint64_t pid) {
  return with_child(*this, pid, [&](Child* c) { return !c->started; });
}

void Task::reap_children(bool all) {
  Child** link = &children;
  while (*link) {
    Child* c = *link;
    Task& t = *c->task;
    uint32_t code = 0;
    if (all) {
      if (!c->task->program.process()->exited()) {      // the program goes on without its parent
        *link = c->next;
        ScopedMutex hold(g_orphans_mutex);
        c->next = g_orphans;
        g_orphans = c;
        continue;
      }
      if (c->started) usermode::wait(t, &code);
    } else if (!c->started || !usermode::wait(t, &code, 1)) {
      link = &c->next;
      continue;
    }
    if (process::ObjectManager* objects = process::system_objects()) objects->process_exited(c->pid, c->task->program.process()->exit_code());
    if (process::Process* parent = program.process(); parent && parent->abi() == process::SyscallAbi::Linux)
      process::linuxabi::note_child_exit(*parent, c->pid, c->task->program.process()->exit_code(), c->task->program.process()->linux_state().exit_signal);      // (kept for wait(): the record itself goes now)
    *link = c->next;
    c->~Child();
    allocator_.deallocate(c);
  }
}

UniquePointer<Task> spawn(process::UserProgram& program, allocators::IAllocator& allocator, const char* name, bool suspended) {
  if (!g.ready || !program.loaded()) return UniquePointer<Task>();
  UniquePointer<Task> task = UniquePointer<Task>::make(allocator, allocator, program, g.nx);
  if (!task) return task;
  // The pages the CPU needs while it is on the program's tables: the entry stubs (code), the interrupt table, and the cores' pages (entry stacks).
  for (uint32_t i = 0; i < g.range_count; ++i) {
    const process::AddressRange& r = g.ranges[i];
    const bool code = i == 0, read_only = i <= 1;
    if (!task->tables.add_identity({r.base, r.size, !read_only, code})) return UniquePointer<Task>();
  }
  if (!task->tables.rebuild(program.address_space())) return UniquePointer<Task>();
  program.address_space().set_deferred_free(true);      // (see Task::sync_tables)
  const process::ProgramStart& start = program.start();
  process::ThreadStart first;
  first.entry = start.entry;
  first.argument = start.argument;
  first.argument2 = start.argument2;
  first.stack_pointer = start.stack_pointer;
  first.fs_base = start.fs_base;
  first.gs_base = start.gs_base;
  first.id = program.process()->main_thread_id();
  UserThread* t = task->add_thread(first);
  if (!t) return UniquePointer<Task>();
  program.process()->attach_runtime(task.get());
  if (program.process()->abi() == process::SyscallAbi::Linux && program.process()->arch() == process::UserArch::X86_64) program.process()->linux_state().handlers_run = true;      // (see on_syscall, on_user_tick, on_user_fault)
  if (suspended) {      // it waits for Task::start_first_thread()
    task->first_thread = t;
  } else {
    __atomic_add_fetch(&task->running_threads, 1, __ATOMIC_ACQ_REL);      // (before the thread can run and end)
    t->thread = kernel::spawn(user_main, t, name);
    t->spawned = t->thread != nullptr;
    if (!t->spawned) return UniquePointer<Task>();
  }
  task->set_name(StringView(name));
  {
    ScopedMutex hold(g_tasks_mutex);
    task->all_next = g_tasks;
    g_tasks = task.get();
    task->registered = true;
  }
  return task;
}

uint32_t remote_operation(uint64_t pid, process::IProcessRuntime::RemoteOp& op) {
  constexpr uint32_t kInvalidCid = 0xC000000Bu;
  Task* task = pin_task(pid);
  if (!task) return kInvalidCid;
  uint32_t status = 0;
  {
    ScopedMutex hold(task->mutex);
    status = process::windowsabi::run_remote(*task->program.process(), op);
    // The layout may have changed: the page tables are rebuilt and given to the threads of that program (on whatever cores they run), as at the end of one of its own system calls.
    using Op = process::IProcessRuntime::RemoteOp;
    const bool layout = op.kind == Op::Allocate || op.kind == Op::Free || op.kind == Op::Protect || op.kind == Op::MapView || op.kind == Op::Unmap;      // (a view that came or went changes the layout too)
    if (layout && status == 0 && !task->sync_tables()) status = 0xC0000017u;
  }
  unpin(task);
  return status;
}

void report() {
  if (!g.allocator) [[unlikely]] return;
  // The programs are pinned and the registry let go: neither it nor a program's lock is held while the console prints (see GatheredText).
  Task* pinned[256];
  const uint32_t count = pin_tasks(ArrayView<Task*>(pinned, 256), [](Task& t) { return t.program.loaded(); });
  GatheredText out(*g.allocator);
  for (Task* task : ArrayView<Task*>(pinned, count)) {
    bool locked = false;
    for (int i = 0; i < 100 && !(locked = task->mutex.try_lock()); ++i) sleep_ms(10);
    out.puts("report: program ");
    out.put_dec(int64_t(task->program.process()->id()));
    out.puts(" ");
    out.puts(task->name);
    out.puts(locked ? "" : " (its lock is held: what follows may be changing)");
    out.puts(", memory ");
    out.put_dec(int64_t(task->program.address_space().resident_bytes() >> 20));
    out.puts(" MiB resident, ");
    out.put_dec(int64_t(task->program.address_space().private_bytes() >> 20));
    out.puts(" MiB of it its own");
    if (task->program.process()->exited()) { out.puts(", ended with "); out.put_hex(task->program.process()->exit_code()); }
    out.puts("\n");
    {
      // Its addresses: what the regions span, the largest gap left below the top (a 32-bit program runs out of addresses long before memory) and the allocations
      // of 8 MiB or more (private or shared).
      const process::AddressSpace& space = task->program.address_space();
      uint64_t spanned = 0, gap = 0, previous_end = 0x10000;
      process::AddressSpace::RegionInfo r;
      for (uint64_t i = 0; i < space.region_count() && space.region_at(i, &r); ++i) {
        spanned += r.size;
        if (r.base > previous_end && r.base - previous_end > gap && r.base <= space.top()) gap = r.base - previous_end;
        previous_end = r.base + r.size;
      }
      if (space.top() > previous_end && space.top() - previous_end > gap) gap = space.top() - previous_end;
      out.puts("  addresses: ");
      out.put_dec(int64_t(spanned >> 20));
      out.puts(" MiB in ");
      out.put_dec(int64_t(space.region_count()));
      out.puts(" regions below ");
      out.put_hex(space.top());
      out.puts(", largest gap ");
      out.put_dec(int64_t(gap >> 20));
      out.puts(" MiB\n");
      uint64_t alloc_id = ~uint64_t{0}, alloc_base = 0, alloc_size = 0;
      bool alloc_shared = false;
      auto flush = [&]() {
        if (alloc_size >= (uint64_t{8} << 20)) {
          out.puts("    ");
          out.put_hex(alloc_base);
          out.puts(alloc_shared ? " shared " : " private ");
          out.put_dec(int64_t(alloc_size >> 20));
          out.puts(" MiB\n");
        }
      };
      for (uint64_t i = 0; i < space.region_count() && space.region_at(i, &r); ++i) {
        if (r.allocation != alloc_id) {
          flush();
          alloc_id = r.allocation, alloc_base = r.base, alloc_size = 0, alloc_shared = false;
        }
        alloc_size += r.size;
        alloc_shared = alloc_shared || space.is_shared(r.base);
      }
      flush();
    }
    const process::ModuleSet* modules = task->program.modules();
    auto where = [&](uint64_t address) { return put_code_address_to(out, modules, address); };
    for (uint64_t i = 0; modules && i < modules->count(); ++i) {      // where its modules are (a library that had to move is not where the others have it)
      out.puts("  module ");
      out.puts(modules->at(i).name.view());
      out.puts(" at ");
      out.put_hex(modules->at(i).base);
      out.puts("\n");
    }
    for (UserThread* t = task->threads; t; t = t->next) {
      out.puts("  thread ");
      out.put_dec(int64_t(t->id >> 20));
      if (t->finished) { out.puts(" finished\n"); continue; }
      out.puts(t->in_call ? " in call " : " running, last seen at ");
      if (t->in_call) {
        out.put_hex(t->call_service);
        out.puts(" from ");
        where(t->call_rip);
      } else {
        where(t->tick_rip);
      }
      out.puts(", calls ");
      out.put_dec(int64_t(t->calls));
      out.puts("\n");
      if (t->in_call && t->call_rsp) {      // return addresses on its stack that point into a module
        uint8_t raw[2048] = {};
        if (!task->program.address_space().read_privileged(t->call_rsp, ByteView(raw, sizeof raw)) && !task->program.address_space().read_privileged(t->call_rsp, ByteView(raw, 256))) continue;
        uint32_t shown = 0;
        for (uint32_t at = 0; at + 8 <= sizeof raw && shown < 12; at += 8) {
          uint64_t w = 0;
          for (uint32_t k = 0; k < 8; ++k) w |= uint64_t{raw[at + k]} << (8 * k);
          bool in_module = false;
          for (uint64_t i = 0; modules && i < modules->count() && !in_module; ++i) in_module = w >= modules->at(i).base && w - modules->at(i).base < modules->at(i).size;
          if (!in_module) continue;
          out.puts("      ");
          where(w);
          out.puts("\n");
          ++shown;
        }
      }
    }
    if (locked) task->mutex.unlock();
    unpin(task);
    out.print();
  }
  if (process::ImageCache* cache = process::image_cache()) {      // the images the programs share (each program's "resident" counts the ones it maps)
    console::puts("report: image cache ");
    console::put_dec(int64_t(cache->count()));
    console::puts(" images, ");
    console::put_dec(int64_t(cache->bytes() >> 20));
    console::puts(" MiB\n");
  }
  if (process::ObjectManager* objects = process::system_objects()) {      // (a full table refuses new tokens and changes to them)
    const process::ObjectManager::SecurityUse use = objects->security_use();
    console::puts("report: security descriptors and tokens ");
    console::put_dec(int64_t(use.entries));
    console::puts(" of ");
    console::put_dec(int64_t(use.capacity));
    console::puts(", ");
    console::put_dec(int64_t(use.bytes >> 10));
    console::puts(" KiB, refused ");
    console::put_dec(int64_t(use.refused));
    console::puts("\n");
  }
  if (process::ImageFileCache* files = process::image_file_cache()) {
    console::puts("report: library files kept ");
    console::put_dec(int64_t(files->count()));
    console::puts(", ");
    console::put_dec(int64_t(files->bytes() >> 20));
    console::puts(" MiB\n");
  }
}

uint32_t thread_snapshot(uint64_t pid, process::IProcessRuntime::ThreadEntry* out, uint32_t capacity) {
  uint64_t ids[process::Process::kMaxThreads], starts[process::Process::kMaxThreads];
  uint64_t tebs[process::Process::kMaxThreads] = {}, stack_bases[process::Process::kMaxThreads] = {}, stack_limits[process::Process::kMaxThreads] = {};
  int32_t priorities[process::Process::kMaxThreads];
  uint32_t n = 0;
  if (Task* task = pin_task(pid)) {
    {
      ScopedMutex hold(task->mutex);
      process::Process& process = *task->program.process();
      n = process.thread_snapshot(ids, starts, priorities, process::Process::kMaxThreads);
      for (uint32_t i = 0; i < n; ++i) {      // the TEB, and the stack its NT_TIB names (StackBase at 8, StackLimit at 16)
        const process::Process::ThreadRecord* record = process.find_thread(ids[i]);
        if (!record || record->teb == 0) continue;
        tebs[i] = record->teb;
        if (!process.read_user_u64(record->teb + 8, &stack_bases[i]) || !process.read_user_u64(record->teb + 16, &stack_limits[i])) stack_bases[i] = stack_limits[i] = 0;
      }
    }
    unpin(task);
  }
  if (n > capacity) n = capacity;
  for (uint32_t i = 0; i < n; ++i) {
    out[i] = process::IProcessRuntime::ThreadEntry();
    out[i].id = ids[i]; out[i].start_address = starts[i]; out[i].priority = priorities[i];
    out[i].teb = tebs[i]; out[i].stack_base = stack_bases[i]; out[i].stack_limit = stack_limits[i];
  }
  return n;
}

uint32_t module_snapshot(uint64_t pid, process::IProcessRuntime::ModuleEntry* out, uint32_t capacity) {
  uint32_t n = 0;
  Task* task = pin_task(pid);
  if (!task) return 0;
  {
    ScopedMutex hold(task->mutex);
    const process::ModuleSet* modules = task->program.modules();
    for (uint64_t i = 0; modules && i < modules->count() && n < capacity; ++i) {
      const process::Module& m = modules->at(i);
      process::IProcessRuntime::ModuleEntry& e = out[n++];
      e = process::IProcessRuntime::ModuleEntry();
      e.base = m.base; e.size = m.size; e.entry = m.entry; e.program = m.main;
      uint32_t k = 0;
      for (; k + 1 < sizeof e.name && k < m.name.size(); ++k) e.name[k] = m.name.view()[k];
      e.name[k] = 0;
    }
  }
  unpin(task);
  return n;
}

uint32_t process_snapshot(ProcessInfo* out, uint32_t capacity) {
  uint32_t n = 0;
  Task* pinned[256];
  const uint32_t count = pin_tasks(ArrayView<Task*>(pinned, capacity < 256 ? capacity : 256), [](Task& t) {
    return t.program.loaded() && !t.program.process()->exited();      // (one that has ended is gone from the list, whatever still holds its record)
  });
  for (Task* task : ArrayView<Task*>(pinned, count)) {
    ProcessInfo& info = out[n++];
    info = ProcessInfo();
    info.id = task->program.process()->id();
    info.parent_id = task->parent_id;
    info.create_time = task->program.process()->create_time;
    __builtin_memcpy(info.name, task->name, sizeof info.name);
    info.windows = task->program.process()->abi() == process::SyscallAbi::Windows;
    info.memory_bytes = task->program.address_space().resident_bytes();
    ScopedMutex hold(task->mutex);
    info.cpu_ticks = task->retired_ticks;
    bool ready = false;
    for (const UserThread* t = task->threads; t; t = t->next) {
      if (t->joined) continue;    // (a joined thread's memory is gone)
      if (!t->spawned || !t->thread) { if (!t->finished) ++info.threads; continue; }      // (a thread that was made suspended is a thread already)
      ++info.threads;
      info.cpu_ticks += t->thread->cpu_ticks;
      if (t->thread->state == ThreadState::Running) info.state = ThreadState::Running;
      else if (t->thread->state == ThreadState::Ready) ready = true;
    }
    if (info.state != ThreadState::Running && ready) info.state = ThreadState::Ready;
    unpin(task);
  }
  return n;
}

bool Task::start_first_thread() {
  UserThread* t = first_thread;
  if (!t || t->spawned) return false;
  program.finish_loading();
  first_thread = nullptr;
  __atomic_add_fetch(&running_threads, 1, __ATOMIC_ACQ_REL);
  t->thread = kernel::spawn(user_main, t, "program");
  t->spawned = t->thread != nullptr;
  if (!t->spawned) __atomic_sub_fetch(&running_threads, 1, __ATOMIC_ACQ_REL);
  return t->spawned;
}

void request_kill(Task& task, uint32_t exit_code) {
#ifdef TCOS_TRACE_SERVICE_FAILURES
  if (task.program.loaded()) {      // who ends whom (a program that ends another one says so; its own end is "process exited")
    UserThread* by = current_user_thread();
    console::puts("process ");
    console::put_dec(static_cast<int64_t>(task.program.process()->id()));
    console::puts(" told to end with ");
    console::put_hex(exit_code);
    console::puts(" by ");
    if (by && by->task && by->task->program.loaded()) console::put_dec(static_cast<int64_t>(by->task->program.process()->id())); else console::puts("the kernel");
    console::puts("\n");
  }
#endif
  task.kill_code = exit_code;
  __atomic_store_n(&task.kill_requested, true, __ATOMIC_RELEASE);
  task.changed.notify_all();      // a thread waiting for another one must see it
  if (process::ObjectManager* objects = process::system_objects()) objects->notify();
}

bool terminate_process(uint64_t pid) {
  Task* task = pin_task(pid);
  if (!task) return false;
  process::Process* process = task->program.process();
  if (process->exited()) {
    unpin(task);
    return false;
  }
  uint32_t code = 1;      // (Windows' TerminateProcess code; Linux ends with SIGKILL, 128 + 9)
  if (process->abi() == process::SyscallAbi::Linux) {
    process->linux_state().exit_signal = 9;      // SIGKILL
    code = 128 + 9;
  }
  request_kill(*task, code);
  task->program.host().wake_blocked();
  unpin(task);
  return true;
}

bool wait(Task& task, uint32_t* exit_code, uint64_t timeout_us) {
  const uint64_t ticks_per_us = hardware::tsc_ticks_per_us() ? hardware::tsc_ticks_per_us() : 1;
  const uint64_t deadline = timeout_us ? hardware::read_tsc() + timeout_us * ticks_per_us : 0;
  for (;;) {
    Thread* to_join = nullptr;
    bool running = false;
    {
      ScopedMutex hold(task.mutex);
      for (UserThread* t = task.threads; t; t = t->next) {
        if (!t->spawned || t->joined || !t->thread) continue;
        if (t->finished) {      // it is leaving: from here on nothing touches its CPU thread but this call
          to_join = t->thread;
          task.retired_ticks += t->thread->cpu_ticks;
          t->thread = nullptr;
          t->joined = true;
          break;
        }
        running = true;
      }
      if (!to_join && running) {
        uint64_t left = 0;
        if (deadline) {
          const uint64_t now = hardware::read_tsc();
          if (now >= deadline) return false;
          left = (deadline - now) / ticks_per_us + 1;
        }
        // (A thread that ends sets `finished` and wakes us without holding the lock, so the wake-up can fall between our look and our sleep: never sleep long.)
        if (left == 0 || left > 2000) left = 2000;
        task.changed.wait(task.mutex, left);
        continue;
      }
    }
    if (!to_join) break;
    join(to_join, 0);      // (it only has to finish leaving)
  }
  task.reap_children(true);      // (the programs it started do not outlive it)
  *exit_code = task.program.process()->exit_code();
  return true;
}

}  // namespace usermode
}  // namespace kernel

#else

namespace kernel {
namespace usermode {
uint32_t process_snapshot(ProcessInfo*, uint32_t) { return 0; }      // (programs only run on x86-64 so far)
uint32_t thread_snapshot(uint64_t, process::IProcessRuntime::ThreadEntry*, uint32_t) { return 0; }
uint32_t remote_operation(uint64_t, process::IProcessRuntime::RemoteOp&) { return 0xC0000002u; }
uint32_t module_snapshot(uint64_t, process::IProcessRuntime::ModuleEntry*, uint32_t) { return 0; }
uint64_t allocate_process_id() { return process::allocate_process_id(); }
bool terminate_process(uint64_t) { return false; }
}  // namespace usermode
}  // namespace kernel

#endif
