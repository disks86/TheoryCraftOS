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

// Host tests of the synchronization objects: events, mutexes and semaphores through the NT services, shared by name between two processes (each driven from a thread of its
// own, with a real lock and condition variable under the system's waiting), waits for any and for all, time-outs, abandoned mutexes, and handle duplication.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Process/Objects.hpp"
#include "Process/Process.hpp"
#include "Process/Syscall.hpp"
#include "Process/WindowsSyscalls.hpp"

using namespace process;

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t align) override { return aligned_alloc(align, (size + align - 1) / align * align); }
  void deallocate(void* p) override { free(p); }
};
static TestAllocator g_names;      // (names of objects are kept in memory from the manager's allocator)

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct SystemSync final : ISystemSync {
  std::mutex m;
  std::condition_variable cv;
  std::unique_lock<std::mutex> held{m, std::defer_lock};
  // (a lock held by the thread that calls lock(): one unique_lock per thread)
  static thread_local std::unique_lock<std::mutex>* mine;
  void lock() override { mine = new std::unique_lock<std::mutex>(m); }
  void unlock() override { delete mine; mine = nullptr; }
  bool wait(uint64_t ns) override {
    if (ns == ~uint64_t{0}) { cv.wait(*mine); return true; }
    return cv.wait_for(*mine, std::chrono::nanoseconds(ns)) == std::cv_status::no_timeout;
  }
  void notify_all() override { cv.notify_all(); }
};
thread_local std::unique_lock<std::mutex>* SystemSync::mine = nullptr;

// One page of "user memory" at kBase.
constexpr uint64_t kBase = 0x100000, kSize = 0x40000;      // (room for a name as long as an UNICODE_STRING allows, and its answer)
struct FakeMemory final : IUserMemory {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(kSize, 0);
  bool read(uint64_t a, ByteView out) override {
    if (a < kBase || a - kBase > bytes.size() || out.size() > bytes.size() - (a - kBase)) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = bytes[a - kBase + i];
    return true;
  }
  bool write(uint64_t a, ConstByteView in) override {
    if (a < kBase || a - kBase > bytes.size() || in.size() > bytes.size() - (a - kBase)) return false;
    for (uint64_t i = 0; i < in.size(); ++i) bytes[a - kBase + i] = in[i];
    return true;
  }
  void put64(uint64_t a, uint64_t v) { for (int i = 0; i < 8; ++i) bytes[a - kBase + i] = uint8_t(v >> (8 * i)); }
  uint64_t get64(uint64_t a) { uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= uint64_t{bytes[a - kBase + i]} << (8 * i); return v; }
};
struct Host final : IProcessHost {
  std::atomic<uint64_t> now{0};
  bool write_console(uint32_t, ConstByteView) override { return true; }
  bool read_console(ByteView, uint64_t* got) override { *got = 0; return true; }
  uint64_t realtime_ns() override { return 0; }
  uint64_t monotonic_ns() override { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
  void sleep_ns(uint64_t) override {}
  void yield() override {}
};

// A process with a memory of its own.
struct Prog {
  FakeMemory memory;
  Host host;
  Process process;
  const ISyscallInterface* iface = syscall_interface(SyscallAbi::Windows, UserArch::X86_64);
  explicit Prog(uint64_t id) : process(id, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, memory, host) {}

  // Puts OBJECT_ATTRIBUTES for `name` (a UTF-8 string; empty: none) at kBase + 0x400 and returns its address (0 for no name).
  uint64_t attributes(const std::string& name) {
    if (name.empty()) return 0;
    const std::string full = "\\BaseNamedObjects\\" + name;
    const uint64_t text = full.size() > 0x380 ? kBase + 0x14000 : kBase + 0x800, unicode = kBase + 0x600, attr = kBase + 0x400;      // (a long name far from the rest)
    for (size_t i = 0; i < full.size(); ++i) { memory.bytes[text - kBase + 2 * i] = uint8_t(full[i]); memory.bytes[text - kBase + 2 * i + 1] = 0; }
    memory.put64(unicode, uint64_t(full.size() * 2) | (uint64_t(full.size() * 2 + 2) << 16));
    memory.put64(unicode + 8, text);
    memory.put64(attr, 0x30);
    memory.put64(attr + 8, 0);
    memory.put64(attr + 16, unicode);
    memory.put64(attr + 24, 0x80);      // OBJ_OPENIF, as kernel32 asks: an existing name is opened (and told), not refused
    return attr;
  }
  // A UNICODE_STRING for `text` (UTF-8, ASCII only here) at `unicode`, its characters at `chars`; `spare` is added to the MaximumLength.
  uint64_t unicode_string(const std::string& text, uint64_t unicode, uint64_t chars, uint32_t spare = 2) {
    for (size_t i = 0; i < text.size(); ++i) { memory.bytes[chars - kBase + 2 * i] = uint8_t(text[i]); memory.bytes[chars - kBase + 2 * i + 1] = 0; }
    memory.put64(unicode, uint64_t(text.size() * 2) | (uint64_t(text.size() * 2 + spare) << 16));
    memory.put64(unicode + 8, chars);
    return unicode;
  }
  // OBJECT_ATTRIBUTES for a path (or a name below `root`), at kBase + 0x400.
  uint64_t path_attributes(const std::string& path, uint64_t root = 0, uint32_t flags = 0x80) {
    const uint64_t attr = kBase + 0x400;
    unicode_string(path, kBase + 0x600, kBase + 0x800);
    memory.put64(attr, 0x30);
    memory.put64(attr + 8, root);
    memory.put64(attr + 16, kBase + 0x600);
    memory.put64(attr + 24, flags);
    return attr;
  }
  std::string text_at(uint64_t chars, uint32_t units) {
    std::string out;
    for (uint32_t i = 0; i < units; ++i) out.push_back(char(memory.bytes[chars - kBase + 2 * i]));
    return out;
  }
  uint32_t call(WindowsSyscallNumber n, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0, uint64_t a4 = 0, uint64_t a5 = 0, uint64_t a6 = 0) {
    SyscallRequest r;
    r.number = uint64_t(n);
    r.args[0] = a0; r.args[1] = a1; r.args[2] = a2; r.args[3] = a3;
    const uint64_t sp = kBase + 0x1000;
    memory.put64(sp + 0x28, a4);
    memory.put64(sp + 0x30, a5);
    memory.put64(sp + 0x38, a6);
    r.user_stack = sp;
    return uint32_t(iface->dispatch(process, r));
  }
  uint64_t out() { return memory.get64(kBase + 0x100); }
  // The handle-making calls write the handle at kBase + 0x100.
  uint32_t make_event(const std::string& name, bool manual, bool initial, uint64_t* handle) {
    const uint32_t s = call(WindowsSyscallNumber::NtCreateEvent, kBase + 0x100, 0x1F0003, attributes(name), manual ? 0 : 1, initial ? 1 : 0);
    *handle = out();
    return s;
  }
  uint32_t make_mutex(const std::string& name, bool owned, uint64_t* handle) {
    const uint32_t s = call(WindowsSyscallNumber::NtCreateMutant, kBase + 0x100, 0x1F0001, attributes(name), owned ? 1 : 0);
    *handle = out();
    return s;
  }
  uint32_t make_semaphore(const std::string& name, int initial, int maximum, uint64_t* handle) {
    const uint32_t s = call(WindowsSyscallNumber::NtCreateSemaphore, kBase + 0x100, 0x1F0003, attributes(name), uint64_t(initial), uint64_t(maximum));
    *handle = out();
    return s;
  }
  // Waits with a timeout in milliseconds (-1: none).
  uint32_t wait(uint64_t handle, int64_t ms) {
    uint64_t timeout = 0;
    if (ms >= 0) { memory.put64(kBase + 0x200, uint64_t(0) - uint64_t(ms) * 10000); timeout = kBase + 0x200; }
    return call(WindowsSyscallNumber::NtWaitForSingleObject, handle, 0, timeout);
  }
  uint32_t wait_many(std::vector<uint64_t> handles, bool all, int64_t ms) {
    for (size_t i = 0; i < handles.size(); ++i) memory.put64(kBase + 0x300 + 8 * i, handles[i]);
    uint64_t timeout = 0;
    if (ms >= 0) { memory.put64(kBase + 0x200, uint64_t(0) - uint64_t(ms) * 10000); timeout = kBase + 0x200; }
    return call(WindowsSyscallNumber::NtWaitForMultipleObjects, handles.size(), kBase + 0x300, all ? 0 : 1, 0, timeout);
  }
};

static void test_events() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    Prog p(1);
    uint64_t manual = 0, automatic = 0;
    CHECK(p.make_event("", true, false, &manual) == 0 && p.make_event("", false, true, &automatic) == 0 && manual != automatic);
    CHECK(p.wait(manual, 0) == 0x102);      // not set
    CHECK(p.call(WindowsSyscallNumber::NtSetEvent, manual, kBase + 0x500) == 0 && p.memory.get64(kBase + 0x500) == 0);
    CHECK(p.wait(manual, 0) == 0 && p.wait(manual, 0) == 0);      // manual reset: stays set
    CHECK(p.call(WindowsSyscallNumber::NtResetEvent, manual, kBase + 0x500) == 0 && p.memory.get64(kBase + 0x500) == 1 && p.wait(manual, 0) == 0x102);
    CHECK(p.wait(automatic, 0) == 0 && p.wait(automatic, 0) == 0x102);      // auto reset: one wait takes it
    CHECK(p.wait(automatic, 20) == 0x102);      // a real time-out
    CHECK(p.call(WindowsSyscallNumber::NtSetEvent, 0x7777) == 0xC0000008u);
    CHECK(p.call(WindowsSyscallNumber::NtSetEvent, automatic) == 0 && p.call(WindowsSyscallNumber::NtPulseEvent, manual) == 0 && p.wait(manual, 0) == 0x102);      // a pulse with nobody waiting
    CHECK(p.call(WindowsSyscallNumber::NtClose, manual) == 0 && p.call(WindowsSyscallNumber::NtSetEvent, manual) == 0xC0000008u);
    CHECK(p.make_event("x", true, false, &manual) == 0 && p.call(WindowsSyscallNumber::NtCreateEvent, kBase + 0x100, 0, 0, 5, 0) == 0xC000000Du);      // a bad type
  }
  set_system_objects(nullptr);
}

static void test_names_between_processes() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    Prog a(1), b(2);
    uint64_t ha = 0, hb = 0, hc = 0;
    CHECK(a.make_event("Shared", true, false, &ha) == 0);
    CHECK(b.make_event("Shared", true, true, &hb) == 0x40000000u);      // the name exists (names are case sensitive): the same object, the state of the first
    CHECK(a.wait(ha, 0) == 0x102 && b.wait(hb, 0) == 0x102);
    CHECK(a.call(WindowsSyscallNumber::NtSetEvent, ha) == 0 && b.wait(hb, 0) == 0);      // set by one, seen by the other
    CHECK(b.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, b.attributes("Shared")) == 0);
    const uint64_t opened = b.out();
    CHECK(b.wait(opened, 0) == 0 && b.call(WindowsSyscallNumber::NtClose, opened) == 0);
    CHECK(b.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, b.attributes("nothere")) == 0xC0000034u);
    CHECK(b.call(WindowsSyscallNumber::NtOpenMutant, kBase + 0x100, 0x1F0001, b.attributes("Shared")) == 0xC0000024u);      // an event, not a mutex
    CHECK(b.make_mutex("Shared", false, &hc) == 0xC0000024u);
    // the object lives as long as one handle does
    CHECK(a.call(WindowsSyscallNumber::NtClose, ha) == 0);
    CHECK(b.wait(hb, 0) == 0);
    CHECK(b.call(WindowsSyscallNumber::NtClose, hb) == 0);
    uint64_t again = 0;
    CHECK(a.make_event("Shared", true, false, &again) == 0);      // gone with its last handle: a new object
    CHECK(a.wait(again, 0) == 0x102);
    // names as long as an UNICODE_STRING allows: 32766 characters with the 18 of \BaseNamedObjects\ (65532 bytes); one more is no name
    const std::string longest(32766 - 18, 'n');
    uint64_t big = 0, big2 = 0;
    CHECK(a.make_event(longest, true, false, &big) == 0);
    CHECK(b.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, b.attributes(longest)) == 0);
    big2 = b.out();
    CHECK(a.call(WindowsSyscallNumber::NtSetEvent, big) == 0 && b.wait(big2, 0) == 0);      // the same object
    CHECK(b.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, b.attributes(longest.substr(1))) == 0xC0000034u);
    CHECK(a.make_event(longest + "n", true, false, &again) == 0xC0000033u);      // STATUS_OBJECT_NAME_INVALID
    CHECK(a.make_mutex(longest, false, &again) == 0xC0000024u);      // the name is taken by an event
    // ObjectNameInformation gives the name back whole
    const uint64_t answer = kBase + 0x28000;
    CHECK(b.call(WindowsSyscallNumber::NtQueryObject, big2, 1, answer, 16 + 65532 + 2, kBase + 0x180) == 0);
    CHECK((b.memory.get64(answer) & 0xFFFF) == 65532 && (b.memory.get64(kBase + 0x180) & 0xFFFFFFFFu) == 16 + 65532 + 2);
    CHECK(b.memory.bytes[answer + 16 - kBase] == '\\' && b.memory.bytes[answer + 16 + 65530 - kBase] == 'n');
    CHECK(b.call(WindowsSyscallNumber::NtQueryObject, big2, 1, answer, 16 + 65532, kBase + 0x180) == 0xC0000004u);      // all or nothing for an object of the object manager
    CHECK(a.call(WindowsSyscallNumber::NtClose, big) == 0 && b.call(WindowsSyscallNumber::NtClose, big2) == 0);
    CHECK(b.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, b.attributes(longest)) == 0xC0000034u);      // gone with its last handle
  }
  set_system_objects(nullptr);
}

static void test_blocking_between_processes() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    Prog a(1), b(2);
    uint64_t ha = 0, hb = 0;
    CHECK(a.make_event("Gate", true, false, &ha) == 0);
    CHECK(b.make_event("Gate", true, false, &hb) == 0x40000000u);
    std::atomic<uint32_t> status{0xFFFFFFFF};
    std::atomic<bool> started{false};
    std::thread waiter([&] { started = true; status = b.wait(hb, -1); });      // waits for ever
    while (!started) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(status == 0xFFFFFFFF);      // still waiting
    CHECK(a.call(WindowsSyscallNumber::NtSetEvent, ha) == 0);
    waiter.join();
    CHECK(status == 0);

    // a mutex: the second process waits until the first lets go; a recursive acquire
    uint64_t ma = 0, mb = 0;
    CHECK(a.make_mutex("Lock", true, &ma) == 0 && b.make_mutex("Lock", false, &mb) == 0x40000000u);
    CHECK(b.wait(mb, 0) == 0x102);      // owned by the other process
    CHECK(a.wait(ma, 0) == 0);          // (its owner may take it again)
    CHECK(a.call(WindowsSyscallNumber::NtReleaseMutant, ma, kBase + 0x500) == 0 && (a.memory.get64(kBase + 0x500) & 0xFFFFFFFFu) == 0xFFFFFFFFu);
    status = 0xFFFFFFFF;
    started = false;
    std::thread locker([&] { started = true; status = b.wait(mb, 5000); });
    while (!started) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(status == 0xFFFFFFFF);
    CHECK(a.call(WindowsSyscallNumber::NtReleaseMutant, ma, 0) == 0);
    locker.join();
    CHECK(status == 0);      // b owns it now
    CHECK(a.call(WindowsSyscallNumber::NtReleaseMutant, ma, 0) == 0xC0000046u);      // not a's
    CHECK(a.wait(ma, 0) == 0x102);
    CHECK(b.call(WindowsSyscallNumber::NtReleaseMutant, mb, 0) == 0);
    CHECK(a.wait(ma, 0) == 0);
  }
  set_system_objects(nullptr);
}

static void test_abandoned() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    Prog a(1), b(2);
    uint64_t ma = 0, mb = 0;
    CHECK(a.make_mutex("Held", true, &ma) == 0 && b.make_mutex("Held", false, &mb) == 0x40000000u);
    CHECK(b.wait(mb, 0) == 0x102);
    a.process.terminate(3);      // the owner's process ends without letting go
    CHECK(b.wait(mb, 0) == 0x80);      // WAIT_ABANDONED_0
    CHECK(b.call(WindowsSyscallNumber::NtReleaseMutant, mb, 0) == 0);
    CHECK(b.wait(mb, 0) == 0);      // the next owner sees an ordinary mutex
  }
  set_system_objects(nullptr);
}

static void test_semaphores_and_multiple() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    Prog p(1);
    uint64_t sem = 0, ev1 = 0, ev2 = 0, mtx = 0;
    CHECK(p.make_semaphore("", 1, 3, &sem) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtCreateSemaphore, kBase + 0x100, 0, 0, 5, 3) == 0xC000000Du);      // initial above maximum
    CHECK(p.wait(sem, 0) == 0 && p.wait(sem, 0) == 0x102);
    CHECK(p.call(WindowsSyscallNumber::NtReleaseSemaphore, sem, 2, kBase + 0x500) == 0 && p.memory.get64(kBase + 0x500) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtReleaseSemaphore, sem, 2, 0) == 0xC0000047u);      // would pass the maximum
    CHECK(p.call(WindowsSyscallNumber::NtReleaseSemaphore, sem, 0, 0) == 0xC000000Du);
    CHECK(p.wait(sem, 0) == 0 && p.wait(sem, 0) == 0 && p.wait(sem, 0) == 0x102);
    // waiting for any
    CHECK(p.make_event("", true, false, &ev1) == 0 && p.make_event("", true, false, &ev2) == 0 && p.make_mutex("", false, &mtx) == 0);
    CHECK(p.wait_many({ev1, ev2}, false, 0) == 0x102);
    CHECK(p.call(WindowsSyscallNumber::NtSetEvent, ev2) == 0 && p.wait_many({ev1, ev2}, false, 0) == 1);
    CHECK(p.wait_many({ev1, ev2, mtx}, false, 0) == 1);      // the first that is ready
    // waiting for all takes nothing until all are ready
    CHECK(p.wait_many({ev1, ev2}, true, 0) == 0x102);
    CHECK(p.call(WindowsSyscallNumber::NtSetEvent, ev1) == 0 && p.wait_many({ev1, ev2, mtx}, true, 0) == 0);
    CHECK(p.wait(mtx, 0) == 0);      // it was taken by the wait: this thread owns it (recursively)
    CHECK(p.wait_many({}, false, 0) == 0xC000000Du);
    CHECK(p.wait_many({ev1, ev1}, true, 0) == 0xC0000030u);      // the same object twice: not for all of them
    CHECK(p.wait_many({ev1, ev1}, false, 0) == 0);                // (but for any)
    std::vector<uint64_t> many(65, ev1);
    CHECK(p.wait_many(many, false, 0) == 0xC000000Du);
  }
  set_system_objects(nullptr);
}

static void test_duplicate_and_close() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    Prog p(1);
    uint64_t ev = 0;
    CHECK(p.make_event("Dup", true, true, &ev) == 0);
    // NtDuplicateObject(-1, handle, -1, &target, 0, 0, options): the options are the seventh argument (on the stack)
    CHECK(p.call(WindowsSyscallNumber::NtDuplicateObject, ~uint64_t{0}, ev, ~uint64_t{0}, kBase + 0x120, 0, 0, 2) == 0);      // (DUPLICATE_SAME_ACCESS: with no access asked for, a copy could not be waited for)
    const uint64_t copy = p.memory.get64(kBase + 0x120);
    CHECK(copy != 0 && copy != ev && p.wait(copy, 0) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtClose, ev) == 0);
    CHECK(p.wait(copy, 0) == 0);      // the copy keeps the object
    CHECK(p.call(WindowsSyscallNumber::NtDuplicateObject, ~uint64_t{0}, copy, ~uint64_t{0}, kBase + 0x120, 0, 0, 3) == 0);      // close the source
    CHECK(p.memory.get64(kBase + 0x120) == copy && p.wait(copy, 0) == 0);      // the handle moved (same process: it keeps its number)
    CHECK(p.call(WindowsSyscallNumber::NtDuplicateObject, 0x1234, copy, ~uint64_t{0}, kBase + 0x120, 0, 0, 0) == 0xC0000008u);      // another process (a handle that is none: a handle of a running one is taken from it)
    // the pseudo handle of the calling thread becomes a real one (what thread libraries do to find themselves again); it needs a thread record
    CHECK(p.call(WindowsSyscallNumber::NtDuplicateObject, ~uint64_t{0}, ~uint64_t{1}, ~uint64_t{0}, kBase + 0x120, 0, 0, 0) == 0xC0000008u);
    p.process.register_main_thread(p.process.main_thread_id(), 0x7FFD0000);
    CHECK(p.call(WindowsSyscallNumber::NtDuplicateObject, ~uint64_t{0}, ~uint64_t{1}, ~uint64_t{0}, kBase + 0x120, 0, 0, 0) == 0);
    CHECK(p.process.files().kind(p.memory.get64(kBase + 0x120) / 4 - 1) == DescriptorKind::Thread && p.wait(p.memory.get64(kBase + 0x120), 0) == 0x102);      // (it has not ended)
    // a thread handle and a file are not synchronization objects, but a thread handle can be waited for
    CHECK(p.call(WindowsSyscallNumber::NtDuplicateObject, ~uint64_t{0}, 0x4444, ~uint64_t{0}, kBase + 0x120, 0, 0, 0) == 0xC0000008u);
  }
  // handles left open when a process goes away give the objects back
  {
    Prog p(2);
    uint64_t ev = 0;
    CHECK(p.make_event("Leak", true, false, &ev) == 0);
  }
  {
    Prog p(3);
    uint64_t ev = 0;
    CHECK(p.make_event("Leak", true, true, &ev) == 0);      // a new object (it would say the name exists if the first one was still there)
  }
  set_system_objects(nullptr);
}

static void test_many_objects() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    // The object table grows past the slots it has in place; the process's handle table is what runs out first, and then a call fails cleanly.
    Prog p(1);
    int made = 0;
    uint64_t last = 0;
    for (int i = 0; i < 9000; ++i) {
      uint64_t h = 0;
      if (p.make_event("", true, false, &h) == 0) { ++made; last = h; }
      else break;
    }
    CHECK(made > int(ObjectManager::kCapacity) && made <= int(Process::kMaxDescriptors) && made < 9000 && p.process.files().kind(0) != DescriptorKind::Closed);
    (void)last;
  }
  set_system_objects(nullptr);
}

static void put32(FakeMemory& m, uint64_t at, uint32_t v) { for (int i = 0; i < 4; ++i) m.bytes[at - kBase + i] = uint8_t(v >> (8 * i)); }
static uint32_t get32(FakeMemory& m, uint64_t at) { uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= uint32_t{m.bytes[at - kBase + i]} << (8 * i); return v; }

static void test_jobs() {
  TestAllocator allocator;
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&allocator);
  set_system_objects(&objects);
  {
    Prog p(1);
    const uint64_t buffer = kBase + 0x1400, returned = kBase + 0x1380;
    const uint64_t self = ~uint64_t{0};
    CHECK(p.call(WindowsSyscallNumber::NtCreateJobObject, kBase + 0x100, 0x1F001F, p.attributes("Job1")) == 0);
    const uint64_t job = p.out();
    CHECK(p.call(WindowsSyscallNumber::NtIsProcessInJob, self, 0) == 0x123);      // in no job yet
    CHECK(p.call(WindowsSyscallNumber::NtAssignProcessToJobObject, job, self) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtAssignProcessToJobObject, job, self) == 0xC0000022u);      // not twice into one job
    CHECK(p.call(WindowsSyscallNumber::NtCreateJobObject, kBase + 0x108, 0x1F001F, 0) == 0);
    const uint64_t inner = p.memory.get64(kBase + 0x108);
    CHECK(p.call(WindowsSyscallNumber::NtAssignProcessToJobObject, inner, self) == 0);      // another job nests inside the first (Windows 8 and later)
    CHECK(p.call(WindowsSyscallNumber::NtIsProcessInJob, self, inner) == 0x124 && p.call(WindowsSyscallNumber::NtIsProcessInJob, self, job) == 0x124);
    CHECK(p.call(WindowsSyscallNumber::NtClose, inner) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtIsProcessInJob, self, 0) == 0x124 && p.call(WindowsSyscallNumber::NtIsProcessInJob, self, job) == 0x124);
    CHECK(p.call(WindowsSyscallNumber::NtAssignProcessToJobObject, 0x7777, self) == 0xC0000008u);
    // accounting and the list of processes
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 1, buffer, 48, returned) == 0 && get32(p.memory, returned) == 48);
    CHECK(get32(p.memory, buffer + 36) == 1 && get32(p.memory, buffer + 40) == 1 && get32(p.memory, buffer + 44) == 0);      // total, active, terminated
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 3, buffer, 64, returned) == 0 && get32(p.memory, buffer) == 1 && get32(p.memory, buffer + 4) == 1 && p.memory.get64(buffer + 8) == 1);
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 3, buffer, 8, returned) == 0xC0000004u);      // not even room for one process id
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 3, buffer, 16, returned) == 0);      // one fits (the job has one process)
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 2, buffer, 10, returned) == 0xC0000004u);
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, 0, 2, buffer, 64, returned) == 0);      // no handle: the job of this process
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 7, buffer, 16, returned) == 0xC00000BBu);      // completion ports are not supported
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 99, buffer, 16, returned) == 0xC0000003u);
    // limits
    for (int i = 0; i < 144; ++i) p.memory.bytes[buffer - kBase + i] = 0;
    put32(p.memory, buffer + 16, 0x8);      // JOB_OBJECT_LIMIT_ACTIVE_PROCESS
    put32(p.memory, buffer + 40, 1);
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, job, 9, buffer, 144) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 9, buffer + 0x100, 144, returned) == 0 && get32(p.memory, buffer + 0x100 + 16) == 0x8 && get32(p.memory, buffer + 0x100 + 40) == 1);
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, job, 2, buffer, 10) == 0xC0000004u);
    put32(p.memory, buffer + 16, 0x2000);      // kill on close is only in the extended structure
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, job, 2, buffer, 64) == 0xC000000Du);
    put32(p.memory, buffer + 16, 0x8);
    put32(p.memory, buffer + 40, 0);
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, job, 2, buffer, 64) == 0);      // an active process limit of 0: nobody joins any more
    // what the manager does with children
    const uint32_t id = objects.job_of_process(1);
    CHECK(id != 0 && objects.job_assign(id, 2) == 0xC0000044u);      // the limit is 0 (and the process already in the job stays)
    CHECK(objects.job_of_process(1) == id);
    put32(p.memory, buffer + 40, 1);
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, job, 2, buffer, 64) == 0);
    CHECK(objects.job_assign(id, 2) == 0xC0000044u);      // the limit is one
    CHECK(objects.job_inherit(1, 5, false) == 0xC0000044u);
    put32(p.memory, buffer + 40, 3);
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, job, 2, buffer, 64) == 0);
    CHECK(objects.job_inherit(1, 5, false) == 0 && objects.job_of_process(5) == id);      // a child joins the job
    CHECK(objects.job_inherit(1, 6, true) == 0xC0000022u);      // breaking away is not allowed
    put32(p.memory, buffer + 16, 0x8 | 0x800);      // JOB_OBJECT_LIMIT_BREAKAWAY_OK
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, job, 2, buffer, 64) == 0);
    CHECK(objects.job_inherit(1, 6, true) == 0 && objects.job_of_process(6) == 0);      // outside the job
    CHECK(objects.job_inherit(77, 8, false) == 0 && objects.job_of_process(8) == 0);      // a process in no job starts one that is in none
    // ending the job
    uint32_t code = 0;
    CHECK(!objects.job_kill_for(1, &code));
    CHECK(p.call(WindowsSyscallNumber::NtTerminateJobObject, job, 7) == 0);
    CHECK(objects.job_kill_for(1, &code) && code == 7 && objects.job_kill_for(5, &code) && code == 7 && !objects.job_kill_for(6, &code));
    objects.process_exited(5, 7);
    CHECK(!objects.job_kill_for(5, &code) && objects.job_of_process(5) == id);      // (it is still said to be in the job)
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 1, buffer, 48, returned) == 0 && get32(p.memory, buffer + 40) == 1 && get32(p.memory, buffer + 44) == 0);
    objects.process_exited(1, 7);
    CHECK(!objects.job_kill_for(1, &code));
    CHECK(p.call(WindowsSyscallNumber::NtQueryInformationJobObject, job, 1, buffer, 48, returned) == 0 && get32(p.memory, buffer + 40) == 0 && get32(p.memory, buffer + 44) == 0 && get32(p.memory, buffer + 36) == 2);      // (nothing counts as terminated)
    // a named job is found again; kill on close
    CHECK(p.call(WindowsSyscallNumber::NtOpenJobObject, kBase + 0x100, 0x1F001F, p.attributes("Job1")) == 0);
    const uint64_t again = p.out();
    CHECK(again != job && p.call(WindowsSyscallNumber::NtOpenJobObject, kBase + 0x100, 0x1F001F, p.attributes("nojob")) == 0xC0000034u);
    CHECK(p.call(WindowsSyscallNumber::NtClose, job) == 0 && p.call(WindowsSyscallNumber::NtClose, again) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtCreateJobObject, kBase + 0x100, 0x1F001F, 0) == 0);
    const uint64_t closing = p.out();
    for (int i = 0; i < 144; ++i) p.memory.bytes[buffer - kBase + i] = 0;
    put32(p.memory, buffer + 16, 0x2000);
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, closing, 9, buffer, 144) == 0);
    const uint32_t closing_id = uint32_t(p.process.files().token(closing / 4 - 1));
    CHECK(objects.job_assign(closing_id, 9) == 0 && objects.job_assign(closing_id, 10) == 0);
    CHECK(!objects.job_kill_for(9, &code));
    CHECK(p.call(WindowsSyscallNumber::NtClose, closing) == 0);      // the last handle: the members end
    CHECK(objects.job_kill_for(9, &code) && code == 1 && objects.job_kill_for(10, &code));
    objects.process_exited(9, 1);
    objects.process_exited(10, 1);
    CHECK(!objects.job_kill_for(9, &code) && objects.job_of_process(9) == 0);
    CHECK(objects.pending_job_kills() == 0);
    // Kill on close after a member has ended: it is not flagged (it would never end again, and every system call would keep looking through the jobs).
    CHECK(p.call(WindowsSyscallNumber::NtCreateJobObject, kBase + 0x100, 0x1F001F, 0) == 0);
    const uint64_t later = p.out();
    CHECK(p.call(WindowsSyscallNumber::NtSetInformationJobObject, later, 9, buffer, 144) == 0);
    const uint32_t later_id = uint32_t(p.process.files().token(later / 4 - 1));
    CHECK(objects.job_assign(later_id, 11) == 0 && objects.job_assign(later_id, 12) == 0);
    objects.process_exited(11, 0);
    CHECK(p.call(WindowsSyscallNumber::NtClose, later) == 0);
    CHECK(objects.pending_job_kills() == 1 && objects.job_kill_for(12, &code) && !objects.job_kill_for(11, &code));      // (only the one still running)
    objects.process_exited(12, 1);
    CHECK(objects.pending_job_kills() == 0 && !objects.job_kill_for(12, &code));
    // The same with TerminateJobObject on a job that stays open.
    CHECK(p.call(WindowsSyscallNumber::NtCreateJobObject, kBase + 0x100, 0x1F001F, 0) == 0);
    const uint64_t open_job = p.out();
    const uint32_t open_id = uint32_t(p.process.files().token(open_job / 4 - 1));
    CHECK(objects.job_assign(open_id, 13) == 0 && objects.job_assign(open_id, 14) == 0);
    CHECK(p.wait(open_job, 0) == 0x102);      // (a job is not signalled while its processes run)
    objects.process_exited(13, 0);
    CHECK(p.wait(open_job, 0) == 0x102);      // (nor when one ends by itself)
    CHECK(objects.job_terminate(open_id, 5) == 0 && objects.pending_job_kills() == 1);
    CHECK(p.wait(open_job, 0) == 0x102);      // (TerminateJobObject signals it once the processes it ends have ended)
    objects.process_exited(14, 5);
    CHECK(objects.pending_job_kills() == 0);
    CHECK(p.wait(open_job, 0) == 0);
    CHECK(objects.job_assign(open_id, 15) == 0 && p.wait(open_job, 0) == 0);      // a new process does not reset it
    CHECK(objects.job_terminate(open_id, 6) == 0 && p.wait(open_job, 0) == 0);
    objects.process_exited(15, 6);
    CHECK(objects.pending_job_kills() == 0 && p.wait(open_job, 0) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtClose, open_job) == 0 && objects.pending_job_kills() == 0);
    // a job, then a new one in its place
    CHECK(p.call(WindowsSyscallNumber::NtCreateJobObject, kBase + 0x100, 0x1F001F, 0) == 0 && p.call(WindowsSyscallNumber::NtAssignProcessToJobObject, p.out(), self) == 0);
  }
  set_system_objects(nullptr);
}

// Directories and symbolic links of the object namespace: names below a directory handle, through a link, the listing, the link's target.
static void test_directories() {
  SystemSync sync;
  ObjectManager objects(sync);
  objects.set_allocator(&g_names);
  set_system_objects(&objects);
  {
    Prog p(1);
    CHECK(p.call(WindowsSyscallNumber::NtCreateDirectoryObject, kBase + 0x100, 3, p.path_attributes("\\BaseNamedObjects\\Dir", 0, 0)) == 0);
    const uint64_t dir = p.out();
    CHECK(p.call(WindowsSyscallNumber::NtCreateDirectoryObject, kBase + 0x100, 3, p.path_attributes("\\BaseNamedObjects\\Dir", 0, 0)) == 0xC0000035u);      // the name is taken
    CHECK(p.call(WindowsSyscallNumber::NtCreateDirectoryObject, kBase + 0x100, 3, p.path_attributes("\\BaseNamedObjects\\Dir", 0, 0x80)) == 0x40000000u);
    CHECK(p.call(WindowsSyscallNumber::NtClose, p.out()) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtCreateEvent, kBase + 0x100, 0x1F0003, p.path_attributes("Child", dir), 0, 0) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, p.path_attributes("\\BaseNamedObjects\\Dir\\Child")) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, p.path_attributes("\\BaseNamedObjects\\Nothing\\Child")) == 0xC000003Au);
    CHECK(p.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, p.path_attributes("Dir\\Child")) == 0xC000003Bu);      // not absolute, and no directory
    CHECK(p.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, p.path_attributes("Dir\\Child", 0x1234)) == 0xC0000008u);      // not a handle
    CHECK(p.call(WindowsSyscallNumber::NtOpenMutant, kBase + 0x100, 0x1F0001, p.path_attributes("\\BaseNamedObjects\\Dir\\Child")) == 0xC0000024u);      // an event
    CHECK(p.call(WindowsSyscallNumber::NtOpenMutant, kBase + 0x100, 0x1F0001, p.path_attributes("\\BaseNamedObjects\\Dir")) == 0xC0000024u);      // a directory
    // the listing: one entry named Child of the type Event
    CHECK(p.call(WindowsSyscallNumber::NtQueryDirectoryObject, dir, kBase + 0xA00, 0x200, 1, 1, kBase + 0x180, kBase + 0x188) == 0);
    CHECK(p.memory.get64(kBase + 0x180) == 1);
    const uint64_t name_chars = p.memory.get64(kBase + 0xA00 + 8), type_chars = p.memory.get64(kBase + 0xA00 + 24);
    CHECK(p.text_at(name_chars, 5) == "Child" && p.text_at(type_chars, 5) == "Event");
    CHECK(p.call(WindowsSyscallNumber::NtQueryDirectoryObject, dir, kBase + 0xA00, 0x200, 1, 0, kBase + 0x180, kBase + 0x188) == 0x8000001Au);      // no more
    CHECK(p.call(WindowsSyscallNumber::NtQueryDirectoryObject, dir, kBase + 0xA00, 0x20, 1, 1, kBase + 0x180, kBase + 0x188) == 0xC0000023u);      // too small
    CHECK(p.call(WindowsSyscallNumber::NtQueryDirectoryObject, 0, kBase + 0xA00, 0x200, 1, 1, kBase + 0x180, kBase + 0x188) == 0xC0000008u);
    // a link to the directory, followed by names below it
    p.unicode_string("\\BaseNamedObjects\\Dir", kBase + 0x680, kBase + 0xC00);
    CHECK(p.call(WindowsSyscallNumber::NtCreateSymbolicLinkObject, kBase + 0x100, 1, p.path_attributes("\\BaseNamedObjects\\Alias", 0, 0), kBase + 0x680) == 0);
    const uint64_t link = p.out();
    CHECK(p.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, p.path_attributes("\\BaseNamedObjects\\Alias\\Child")) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtOpenDirectoryObject, kBase + 0x100, 3, p.path_attributes("\\BaseNamedObjects\\Alias")) == 0);      // followed to the directory
    CHECK(p.call(WindowsSyscallNumber::NtOpenSymbolicLinkObject, kBase + 0x100, 1, p.path_attributes("\\BaseNamedObjects\\Alias")) == 0);
    CHECK(p.call(WindowsSyscallNumber::NtCreateEvent, kBase + 0x100, 0x1F0003, p.path_attributes("Child", link), 0, 0) == 0xC0000024u);      // a link is no directory
    // the target: the characters with an end mark, and the length told when the string is too small
    p.unicode_string("", kBase + 0xB00, kBase + 0xB40, 0);
    p.memory.put64(kBase + 0xB00, uint64_t(0x80) << 16);
    CHECK(p.call(WindowsSyscallNumber::NtQuerySymbolicLinkObject, link, kBase + 0xB00, kBase + 0x190) == 0);
    const uint32_t units = 21;      // \BaseNamedObjects\Dir
    CHECK(p.memory.get64(kBase + 0xB00) % 0x10000 == 2 * units && p.text_at(kBase + 0xB40, units) == "\\BaseNamedObjects\\Dir");
    p.memory.put64(kBase + 0xB00, uint64_t(2 * units) << 16);
    CHECK(p.call(WindowsSyscallNumber::NtQuerySymbolicLinkObject, link, kBase + 0xB00, kBase + 0x190) == 0xC0000023u && p.memory.get64(kBase + 0x190) % 0x100000000ull == 2 * units + 2);
    // a link to the root makes \??\GLOBALROOT
    CHECK(p.call(WindowsSyscallNumber::NtOpenEvent, kBase + 0x100, 0x1F0003, p.path_attributes("\\??\\GLOBALROOT\\BaseNamedObjects\\Dir\\Child")) == 0);
    // a handle to a symbolic link is not a directory
    CHECK(p.call(WindowsSyscallNumber::NtQueryDirectoryObject, link, kBase + 0xA00, 0x200, 1, 1, kBase + 0x180, kBase + 0x188) == 0xC0000024u);
  }
  set_system_objects(nullptr);
}

// A data section of a file is a copy of it: writes and reads through file handles keep the copy and the file the same (SQLite writes pages with WriteFile and reads
// them back through a view).
static void test_file_section_coherence() {
  SystemSync sync;
  TestAllocator allocator;
  ObjectManager objects(sync);
  objects.set_allocator(&allocator);
  filesystem::RamFileSystem fs(allocator);
  {
    UniquePointer<filesystem::IFile> f;
    CHECK(fs.open_file("/db", filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok);
    std::string pages(8192, 'a');
    uint64_t n = 0;
    CHECK(f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(pages.data()), pages.size()), &n) == filesystem::Status::Ok && n == pages.size());
  }
  auto bytes = [](const char* text) { return ConstByteView(reinterpret_cast<const uint8_t*>(text), strlen(text)); };
  // What NtWriteFile does: write the file, then tell the sections.
  auto write_file = [&](const char* path, uint64_t offset, ConstByteView data) {
    UniquePointer<filesystem::IFile> f;
    uint64_t n = 0;
    if (fs.open_file(path, filesystem::OpenMode::CreateOrOpen, &f) == filesystem::Status::Ok) f->write(offset, data, &n);
    objects.file_written(path, offset, data);
  };
  CHECK(!objects.any_file_sections());
  const ObjectManager::Created reader = objects.create_section("", 0, 0x02 /* PAGE_READONLY */, 0x800000, &fs, "/db");
  CHECK(reader.id != 0 && objects.any_file_sections());
  uint8_t* view = nullptr;
  uint64_t view_size = 0;
  SharedMemory* owner = nullptr;
  CHECK(objects.section_memory(reader.id, &view, &view_size, &owner) && view_size == 8192 && view[0] == 'a');
  write_file("/db", 4096, bytes("page two"));
  CHECK(memcmp(view + 4096, "page two", 8) == 0 && view[4104] == 'a');
  objects.file_written("/DB", 0, bytes("case"));      // (names compare as the file system does)
  write_file("/db", 0, bytes("case"));
  CHECK(memcmp(view, "case", 4) == 0);
  std::string tail(400, 'b');
  write_file("/db", 8000, ConstByteView(reinterpret_cast<const uint8_t*>(tail.data()), tail.size()));      // runs past the end: only the part inside
  CHECK(view[8000] == 'b' && view[8191] == 'b');
  objects.file_written("/db", 9000, bytes("outside"));      // all past the end: nothing
  objects.file_written("/other", 0, bytes("zzzz"));
  CHECK(view[0] == 'c');
  uint8_t got[16] = {};
  memset(got, 'r', sizeof(got));
  objects.file_read("/db", 96, ByteView(got, sizeof(got)));      // a read-only section has nothing the file lacks
  CHECK(got[4] == 'r');

  const ObjectManager::Created writer = objects.create_section("", 0, 0x04 /* PAGE_READWRITE */, 0x800000, &fs, "/db");
  uint8_t* written = nullptr;
  CHECK(writer.id != 0 && objects.section_memory(writer.id, &written, &view_size, &owner));
  memcpy(written + 100, "from view", 9);
  objects.file_read("/db", 96, ByteView(got, sizeof(got)));
  CHECK(memcmp(got + 4, "from view", 9) == 0 && got[3] == 'a');      // a read sees what the writable view holds
  memset(got, 'r', sizeof(got));
  objects.file_read("/db", 8398, ByteView(got, sizeof(got)));      // a read over the end of the section (8400 bytes, the file grew): the part inside
  CHECK(got[0] == 'b' && got[1] == 'b' && got[2] == 'r');
  write_file("/db", 200, bytes("by WriteFile"));
  CHECK(memcmp(written + 200, "by WriteFile", 12) == 0);
  objects.release(writer.id);      // the writable section goes: written back, and the other copy has what it wrote
  CHECK(memcmp(view + 100, "from view", 9) == 0 && memcmp(view + 200, "by WriteFile", 12) == 0);
  {
    UniquePointer<filesystem::IFile> f;
    char back[12] = {};
    uint64_t n = 0;
    CHECK(fs.open_file("/db", filesystem::OpenMode::Read, &f) == filesystem::Status::Ok && f->read(200, ByteView(reinterpret_cast<uint8_t*>(back), 12), &n) == filesystem::Status::Ok);
    CHECK(n == 12 && memcmp(back, "by WriteFile", 12) == 0);
  }
  objects.release(reader.id);
  CHECK(!objects.any_file_sections());
}

// I/O completion ports: a packet posted while threads wait in NtRemoveIoCompletion goes to the newest of them (and never sits in the queue); a wait for the port object
// itself is satisfied while packets are queued and takes none; closing the last handle runs the port down even while something else still holds it.
static void test_completion_ports() {
  SystemSync sync;
  TestAllocator allocator;
  ObjectManager objects(sync);
  objects.set_allocator(&allocator);      // (the ports' queues come from it)
  set_system_objects(&objects);
  {
    Prog p(1);
    CHECK(p.call(WindowsSyscallNumber::NtCreateIoCompletion, kBase + 0x100, 0x1F0003, 0, 0) == 0);
    const uint64_t port = p.out();
    const uint32_t id = uint32_t(p.process.files().token(port / 4 - 1));
    CHECK(p.wait(port, 0) == 0x102);      // nothing queued: not signalled
    // two waiters: the newest takes the first packet, the older the second, the third is queued
    ObjectManager::PortWaiter older, newer;
    process::io::Packet packet;
    sync.lock();
    CHECK(objects.port_wait_begin_locked(id, &older) && objects.port_wait_begin_locked(id, &newer));
    packet.key = 3; CHECK(objects.port_post_locked(id, packet));
    packet.key = 4; CHECK(objects.port_post_locked(id, packet));
    packet.key = 5; CHECK(objects.port_post_locked(id, packet));
    CHECK(newer.filled && newer.handed.key == 3 && older.filled && older.handed.key == 4 && objects.port_depth_locked(id) == 1);
    newer.filled = false;      // (it took its packet)
    objects.port_wait_end_locked(id, &newer);
    objects.port_wait_end_locked(id, &older);      // (it left without taking its packet: the packet goes back to the queue)
    CHECK(objects.port_depth_locked(id) == 2);
    sync.unlock();
    CHECK(p.wait(port, 0) == 0 && p.wait(port, 0) == 0);      // a wait for the port takes nothing
    CHECK(p.call(WindowsSyscallNumber::NtRemoveIoCompletion, port, kBase + 0x180, kBase + 0x188, kBase + 0x190, 0) == 0 && p.memory.get64(kBase + 0x180) == 5);
    CHECK(p.call(WindowsSyscallNumber::NtRemoveIoCompletion, port, kBase + 0x180, kBase + 0x188, kBase + 0x190, 0) == 0 && p.memory.get64(kBase + 0x180) == 4);
    p.memory.put64(kBase + 0x1A0, 0);      // (a timeout of zero)
    CHECK(p.call(WindowsSyscallNumber::NtRemoveIoCompletion, port, kBase + 0x180, kBase + 0x188, kBase + 0x190, kBase + 0x1A0) == 0x102);
    // the last handle closed: a waiter is told, also when something that is not a handle keeps the port
    ObjectManager::PortWaiter waiting;
    objects.add_internal_ref(id);
    sync.lock();
    CHECK(objects.port_wait_begin_locked(id, &waiting));
    sync.unlock();
    CHECK(p.call(WindowsSyscallNumber::NtClose, port) == 0);
    sync.lock();
    CHECK(waiting.abandoned && objects.ready_locked(id, 0));
    objects.port_wait_end_locked(id, &waiting);
    sync.unlock();
    objects.release_internal(id);
    CHECK(objects.kind(id) == ObjectKind::None);      // (gone with its last reference)
  }
  // an object closed while a thread waits for it stays that object until the wait ends: a new object made meanwhile does not take its place (the wait would end
  // when the new one is signalled)
  {
    Prog p(3);
    uint64_t closed = 0, fresh = 0;
    CHECK(p.make_event("", false, false, &closed) == 0);
    std::atomic<uint32_t> result{0};
    std::thread waiting([&] { result = p.wait(closed, 300); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(p.call(WindowsSyscallNumber::NtClose, closed) == 0);
    for (int i = 0; i < 4; ++i) {      // (a few new objects: any of them could have had the slot)
      CHECK(p.make_event("", true, true, &fresh) == 0);
      CHECK(p.call(WindowsSyscallNumber::NtSetEvent, fresh, 0) == 0);
    }
    waiting.join();
    CHECK(result == 0x102u);
  }
  // a thread blocked in NtRemoveIoCompletion wakes with STATUS_ABANDONED_WAIT_0 when the port is closed under it
  {
    Prog p(2);
    CHECK(p.call(WindowsSyscallNumber::NtCreateIoCompletion, kBase + 0x100, 0x1F0003, 0, 0) == 0);
    const uint64_t port = p.out();
    std::atomic<uint32_t> result{0};
    std::thread blocked([&] { result = p.call(WindowsSyscallNumber::NtRemoveIoCompletion, port, kBase + 0x180, kBase + 0x188, kBase + 0x190, 0); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(p.call(WindowsSyscallNumber::NtClose, port) == 0);
    blocked.join();
    CHECK(result == 0x80u);
  }
  set_system_objects(nullptr);
}

int main() {
  test_file_section_coherence();
  test_directories();
  test_jobs();
  test_events();
  test_names_between_processes();
  test_blocking_between_processes();
  test_abandoned();
  test_semaphores_and_multiple();
  test_duplicate_and_close();
  test_many_objects();
  test_completion_ports();
  if (g_failed) { printf("WindowsObjectTest: %d failed\n", int(g_failed)); return 1; }
  printf("WindowsObjectTest: all passed\n");
  return 0;
}
