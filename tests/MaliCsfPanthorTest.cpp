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

// The panthor user interface (docs/Hardware/Arm/MaliValhallCsf.md 17, 15.2 steps 1 and 7) of MaliCsfPanthorFile on the board of
// tests/FakeMaliCsfBoard.hpp: the DRM argument copies, every ioctl with its checks and error codes, the obj_array stride rules, VM_BIND's map,
// replace, split and sparse paths against the GPU page tables, asynchronous binds and their fences, GROUP_SUBMIT through the scheduler with
// syncobj waits and signals (also on an earlier job of the same submit), mmap() offsets and the user MMIO page across a runtime suspend, and the
// release of everything when the file closes, also after an allocation failure at each step.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "FakeMaliCsfBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPanthor.hpp"

using namespace hardware::mali_csf;
using namespace hardware::mali_csf::panthor;
using drivertest::FakeMaliCsfBoard;

namespace {

int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

// The DRM core of one process: its memory (a window at kBase), its syncobjs, its clocks.
class Host final : public IPanthorHost {
 public:
  static constexpr uint64_t kBase = 0x7F00'0000'0000ull, kBytes = 1u << 20;
  std::vector<uint8_t> memory = std::vector<uint8_t>(kBytes);
  uint64_t next = 0;
  std::map<uint32_t, std::map<uint64_t, PanthorFence>> syncobjs;
  uint64_t clock = 5'000'000'123ull;
  uint32_t signals = 0;

  bool inside(uint64_t address, uint64_t size) const { return address >= kBase && address - kBase <= kBytes && size <= kBytes - (address - kBase); }
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (!inside(address, out.size())) return false;
    return out.copy_from(ConstByteView(memory.data() + (address - kBase), out.size()));
  }
  bool copy_to_user(uint64_t address, ConstByteView in) override {
    if (!inside(address, in.size())) return false;
    return ByteView(memory.data() + (address - kBase), in.size()).copy_from(in);
  }
  bool syncobj_exists(uint32_t handle) override { return syncobjs.count(handle) != 0; }
  int syncobj_find_fence(uint32_t handle, uint64_t point, PanthorFence* out) override {
    auto s = syncobjs.find(handle);
    if (s == syncobjs.end()) return -2;
    auto f = s->second.find(point);
    if (f == s->second.end()) return -22;
    *out = f->second;
    return 0;
  }
  int syncobj_signal(uint32_t handle, uint64_t point, const PanthorFence& fence) override {
    syncobjs[handle][point] = fence;
    ++signals;
    return 0;
  }
  uint64_t monotonic_ns(bool raw) override { return clock += raw ? 7 : 1000; }

  // A copy of `bytes` in user memory (64-byte aligned); its address.
  uint64_t place(const std::vector<uint8_t>& bytes) {
    next = (next + 63) & ~uint64_t{63};
    const uint64_t at = kBase + next;
    if (!bytes.empty()) (void)copy_to_user(at, ConstByteView(bytes.data(), bytes.size()));
    next += bytes.size() ? bytes.size() : 64;
    return at;
  }
  std::vector<uint8_t> read(uint64_t address, uint64_t size) {
    std::vector<uint8_t> out(size);
    (void)copy_from_user(address, ByteView(out.data(), size));
    return out;
  }
};

// A little-endian structure under construction.
struct Bytes {
  std::vector<uint8_t> b;
  explicit Bytes(size_t size) : b(size) {}
  Bytes& w8(size_t at, uint64_t v) { b.at(at) = static_cast<uint8_t>(v); return *this; }
  Bytes& w32(size_t at, uint64_t v) { for (int i = 0; i < 4; ++i) b.at(at + i) = static_cast<uint8_t>(v >> (8 * i)); return *this; }
  Bytes& w64(size_t at, uint64_t v) { for (int i = 0; i < 8; ++i) b.at(at + i) = static_cast<uint8_t>(v >> (8 * i)); return *this; }
  uint32_t r32(size_t at) const { uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= uint32_t{b.at(at + i)} << (8 * i); return v; }
  uint64_t r64(size_t at) const { uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= uint64_t{b.at(at + i)} << (8 * i); return v; }
};
uint32_t r32(const std::vector<uint8_t>& v, size_t at) { Bytes b(0); b.b = v; return b.r32(at); }
uint64_t r64(const std::vector<uint8_t>& v, size_t at) { Bytes b(0); b.b = v; return b.r64(at); }

struct Listener final : IMaliCsfUserMmioListener {
  uint32_t calls = 0;
  void unmap_user_mmio() override { ++calls; }
};

// The board, a started device and one open file.
struct Fixture {
  explicit Fixture(bool privileged = false, FakeMaliCsfBoard::Options options = {}) : board(options) {
    started = device.start(board.config()) == Status::Ok;
    device.set_autosuspend(false);
    PanthorFileConfig c;
    c.device = &device;
    c.host = &host;
    c.privileged = privileged;
    file = std::make_unique<MaliCsfPanthorFile>(c);
  }
  ~Fixture() {
    file.reset();
    device.stop();
  }
  // ioctl(fd, DRM_IOWR(nr, size of `arg`), arg) with `arg` read back.
  int call(uint32_t nr, Bytes& arg) {
    const uint64_t at = host.place(arg.b);
    const int r = file->ioctl_user(ioctl_request(kIocRead | kIocWrite, static_cast<uint32_t>(arg.b.size()), nr), at);
    arg.b = host.read(at, arg.b.size());
    return r;
  }
  uint32_t vm_create(uint64_t user_va = 0) {
    Bytes a(16);
    a.w64(8, user_va);
    return call(kVmCreate, a) == 0 ? a.r32(4) : 0;
  }
  uint32_t bo_create(uint64_t size, uint32_t flags = 0, uint32_t exclusive = 0) {
    Bytes a(24);
    a.w64(0, size).w32(8, flags).w32(12, exclusive);
    return call(kBoCreate, a) == 0 ? a.r32(16) : 0;
  }
  // An obj_array at `at` of `arg`.
  void array(Bytes& arg, size_t at, const std::vector<Bytes>& elements, uint32_t stride = 0) {
    std::vector<uint8_t> all;
    uint32_t s = stride ? stride : (elements.empty() ? 0 : static_cast<uint32_t>(elements[0].b.size()));
    for (const Bytes& e : elements) {
      std::vector<uint8_t> one = e.b;
      one.resize(s);
      all.insert(all.end(), one.begin(), one.end());
    }
    arg.w32(at, s).w32(at + 4, elements.size()).w64(at + 8, elements.empty() ? 0 : host.place(all));
  }
  static Bytes bind_op(uint32_t flags, uint32_t bo, uint64_t bo_offset, uint64_t va, uint64_t size) {
    Bytes op(kVmBindOpBytes);
    op.w32(0, flags).w32(4, bo).w64(8, bo_offset).w64(16, va).w64(24, size);
    return op;
  }
  int bind(uint32_t vm, std::vector<Bytes> ops, uint32_t flags = 0) {
    Bytes a(24);
    a.w32(0, vm).w32(4, flags);
    array(a, 8, ops);
    return call(kVmBind, a);
  }
  uint32_t group_create(uint32_t vm, uint8_t priority = 1, uint32_t queues = 1) {
    Bytes a(56);
    std::vector<Bytes> q;
    for (uint32_t i = 0; i < queues; ++i) q.push_back(Bytes(8).w8(0, 1).w32(4, 4096));
    array(a, 0, q);
    a.w8(16, 4).w8(17, 4).w8(18, 1).w8(19, priority);
    a.w64(24, 0x50005).w64(32, 0x50005).w64(40, 1).w32(48, vm);
    return call(kGroupCreate, a) == 0 ? a.r32(52) : 0;
  }

  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  Host host;
  std::unique_ptr<MaliCsfPanthorFile> file;
  bool started = false;
};

bool released(FakeMaliCsfBoard& board) {
  const bool ok = board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0;
  if (!ok)
    printf("  live: %llu device, %llu heap\n", (unsigned long long)board.arena.live_device_allocations(),
           (unsigned long long)board.arena.live_heap_allocations());
  return ok;
}

void test_ioctl_plan() {
  IoctlPlan plan;
  CHECK(ioctl_plan(0x0000'6400 | 0x41, &plan) == 0 && plan.nr == 1 && plan.in_bytes == 0 && plan.out_bytes == 0 && plan.kernel_bytes == 16);   // _IO
  CHECK(ioctl_plan(ioctl_request(kDevQuery), &plan) == 0 && plan.nr == 0 && plan.in_bytes == 16 && plan.out_bytes == 16 && plan.kernel_bytes == 16);
  // An older, smaller structure: only its bytes are copied, the kernel buffer keeps the driver's size.
  CHECK(ioctl_plan(ioctl_request(kIocRead | kIocWrite, 8, kVmCreate), &plan) == 0 && plan.in_bytes == 8 && plan.out_bytes == 8 && plan.kernel_bytes == 16);
  // A larger one: the buffer grows to it.
  CHECK(ioctl_plan(ioctl_request(kIocRead | kIocWrite, 64, kGroupCreate), &plan) == 0 && plan.kernel_bytes == 64);
  // Directions only where both codes have them.
  CHECK(ioctl_plan(ioctl_request(kIocWrite, 16, kVmCreate), &plan) == 0 && plan.in_bytes == 16 && plan.out_bytes == 0);
  CHECK(ioctl_plan(ioctl_request(kIocRead, 16, kVmCreate), &plan) == 0 && plan.in_bytes == 0 && plan.out_bytes == 16);
  CHECK(ioctl_plan(0x0000'6500 | 0x40, &plan) == kEnotty);                       // not type 'd'
  CHECK(ioctl_plan(0xC010'6400 | 0x09, &plan) == kDrmCoreIoctl);                // GEM_CLOSE: the DRM core's
  CHECK(ioctl_plan(0xC010'6400 | 0xA0, &plan) == kDrmCoreIoctl);
  CHECK(ioctl_plan(ioctl_request(kIocRead | kIocWrite, 16, kIoctlCount), &plan) == kEinval);   // no 18th panthor ioctl
  for (uint32_t nr = 0; nr < kIoctlCount; ++nr) CHECK(((ioctl_request(nr) >> 16) & 0x3FFF) == kIoctlBytes[nr]);
  CHECK(ioctl_request(kGroupSubmit) == 0xC0186449u);   // DRM_IOWR(0x49, 24 bytes)
  CHECK(errno_of(Status::Ok) == 0 && errno_of(Status::Lost) == kEnodev && errno_of(Status::MmuStuck) == kEio && errno_of(Status::NotFound) == kEinval);
}

void test_dev_query() {
  Fixture f;
  CHECK(f.started);
  // Pointer 0: the sizes.
  const uint32_t sizes[] = {kGpuInfoBytes, kCsifInfoBytes, kTimestampInfoBytes, kPrioritiesInfoBytes, kMmuInfoBytes};
  for (uint32_t type = 0; type < 5; ++type) {
    Bytes q(16);
    q.w32(0, type);
    CHECK(f.call(kDevQuery, q) == 0 && q.r32(4) == sizes[type]);
  }
  Bytes unknown(16);
  unknown.w32(0, 5);
  CHECK(f.call(kDevQuery, unknown) == kEinval);
  // GPU_INFO, into a larger user structure (the excess comes back zero).
  std::vector<uint8_t> big(kGpuInfoBytes + 24, 0xAA);
  const uint64_t out = f.host.place(big);
  Bytes q(16);
  q.w32(0, kQueryGpuInfo).w32(4, kGpuInfoBytes + 24).w64(8, out);
  CHECK(f.call(kDevQuery, q) == 0);
  std::vector<uint8_t> info = f.host.read(out, kGpuInfoBytes + 24);
  CHECK(r32(info, 0) == 0xA8670000u);         // gpu_id
  CHECK(r32(info, 8) == 0x40A4501u);          // csf_id
  CHECK(r32(info, 12) == 0x07120206u);        // l2_features
  CHECK(r32(info, 24) == 0x2830u);            // mmu_features
  CHECK(r32(info, 32) == 2048u);              // max_threads
  CHECK(r32(info, 44) == 1u);                 // coherency_features
  CHECK(r32(info, 64) == 0xFFu);              // as_present
  CHECK(r32(info, 68) == kCoherencyNone);     // not dma-coherent
  CHECK(r64(info, 72) == 0x50005u && r64(info, 80) == 1u && r64(info, 88) == 1u);
  CHECK(r64(info, kGpuInfoBytes) == 0 && r64(info, kGpuInfoBytes + 16) == 0);
  // Too small a user structure.
  q.w32(4, kGpuInfoBytes - 8);
  CHECK(f.call(kDevQuery, q) == kEinval);
  // A pointer outside the caller's memory.
  q.w32(4, kGpuInfoBytes).w64(8, 0x1000);
  CHECK(f.call(kDevQuery, q) == kEfault);
  // CSIF_INFO from the firmware's interface (8 CSGs of 8 CSs, 96 registers, 8 scoreboards).
  const uint64_t csif = f.host.place(std::vector<uint8_t>(kCsifInfoBytes));
  q.w32(0, kQueryCsifInfo).w32(4, kCsifInfoBytes).w64(8, csif);
  CHECK(f.call(kDevQuery, q) == 0);
  std::vector<uint8_t> c = f.host.read(csif, kCsifInfoBytes);
  CHECK(r32(c, 0) == 8 && r32(c, 4) == 8 && r32(c, 8) == 96 && r32(c, 12) == 8 && r32(c, 16) == 4 && r32(c, 20) == 0);
  // Priorities: LOW and MEDIUM only without privilege.
  const uint64_t prio = f.host.place(std::vector<uint8_t>(4));
  q.w32(0, kQueryGroupPrioritiesInfo).w32(4, 4).w64(8, prio);
  CHECK(f.call(kDevQuery, q) == 0 && f.host.read(prio, 1)[0] == 0x3);
  Fixture root(true);
  const uint64_t prio2 = root.host.place(std::vector<uint8_t>(4));
  Bytes q2(16);
  q2.w32(0, kQueryGroupPrioritiesInfo).w32(4, 4).w64(8, prio2);
  CHECK(root.call(kDevQuery, q2) == 0 && root.host.read(prio2, 1)[0] == 0xF);
  // MMU_INFO: 4 KiB pages and 2 MiB blocks.
  const uint64_t mmu = f.host.place(std::vector<uint8_t>(8));
  q.w32(0, kQueryMmuInfo).w32(4, 8).w64(8, mmu);
  CHECK(f.call(kDevQuery, q) == 0 && r64(f.host.read(mmu, 8), 0) == 0x201000u);
}

void test_timestamp_info() {
  Fixture f;
  auto& regs = f.board.gpu.registers();
  regs.poke(0x098, 0x89ABCDEF);   // TIMESTAMP
  regs.poke(0x09C, 0x01234567);
  regs.poke(0x088, 0x1000);       // TIMESTAMP_OFFSET
  regs.poke(0x090, 777);          // CYCLE_COUNT
  auto query = [&](uint32_t flags, uint32_t size, std::vector<uint8_t>* result) {
    std::vector<uint8_t> in(size);
    Bytes s(size);
    if (size >= 28) s.w32(24, flags);
    const uint64_t at = f.host.place(s.b);
    Bytes q(16);
    q.w32(0, kQueryTimestampInfo).w32(4, size).w64(8, at);
    const int r = f.call(kDevQuery, q);
    *result = f.host.read(at, size);
    return r;
  };
  std::vector<uint8_t> t;
  // Flags 0: GPU timestamp, offset and frequency.
  CHECK(query(0, kTimestampInfoBytes, &t) == 0);
  CHECK(r64(t, 0) == FakeMaliCsfBoard::kTimerHz && r64(t, 8) == 0x0123456789ABCDEFull && r64(t, 16) == 0x1000);
  CHECK(r32(t, 24) == 0 && r32(t, 28) == 0 && r64(t, 32) == 0 && r64(t, 40) == 0 && r64(t, 48) == 0);
  // The CPU clock, the cycle counter and the duration, without the frequency.
  CHECK(query(kTimeGpu | kTimeCpuMonotonic | kTimeCycleCount | kTimeDuration, kTimestampInfoBytes, &t) == 0);
  CHECK(r64(t, 0) == 0 && r64(t, 16) == 0 && r64(t, 32) == 777);
  CHECK(r32(t, 28) > 0);                                       // duration
  CHECK(r64(t, 40) == 5 && r64(t, 48) < 1'000'000'000u && r64(t, 48) > 0);
  CHECK(r32(t, 24) == (kTimeGpu | kTimeCpuMonotonic | kTimeCycleCount | kTimeDuration));   // (left as given)
  CHECK(query(kTimeCpuMonotonicRaw, kTimestampInfoBytes, &t) == 0 && r64(t, 8) == 0 && r64(t, 40) == 5);
  // Bad flags: a CPU clock type 3, an unknown bit.
  CHECK(query(3u << 1, kTimestampInfoBytes, &t) == kEinval);
  CHECK(query(1u << 8, kTimestampInfoBytes, &t) == kEinval);
  // A larger structure: zero excess is accepted (and zeroed back), non-zero excess is E2BIG.
  CHECK(query(kTimeGpu, kTimestampInfoBytes + 8, &t) == 0 && r64(t, kTimestampInfoBytes) == 0);
  Bytes s(kTimestampInfoBytes + 8);
  s.w32(24, kTimeGpu).w8(kTimestampInfoBytes + 3, 1);
  const uint64_t at = f.host.place(s.b);
  Bytes q(16);
  q.w32(0, kQueryTimestampInfo).w32(4, kTimestampInfoBytes + 8).w64(8, at);
  CHECK(f.call(kDevQuery, q) == kE2big);
  // Too small.
  CHECK(query(kTimeGpu, 40, &t) == kEinval);
  // Suspended: the query wakes the GPU.
  CHECK(f.device.suspend() == Status::Ok);
  CHECK(query(kTimeGpu, kTimestampInfoBytes, &t) == 0 && f.device.state() == DeviceState::Active);
}

void test_vms() {
  Fixture f;
  Bytes bad(16);
  bad.w32(0, 1);
  CHECK(f.call(kVmCreate, bad) == kEinval);   // flags MBZ
  Bytes a(16);
  CHECK(f.call(kVmCreate, a) == 0 && a.r32(4) == 1);
  const MaliCsfVm* vm = f.device.vm(f.file->device_vm(1));
  CHECK(vm && a.r64(8) == vm->layout().kernel_start);
  // A user range above full - 256 MiB is EINVAL (9.3).
  Bytes huge(16);
  huge.w64(8, uint64_t{1} << 48);
  CHECK(f.call(kVmCreate, huge) == kEinval);
  // 32 per file, then EBUSY.
  for (uint32_t i = 2; i <= kMaxFileVms; ++i) CHECK(f.vm_create() == i);
  Bytes more(16);
  CHECK(f.call(kVmCreate, more) == kEbusy);
  Bytes state(8);
  state.w32(0, 3);
  CHECK(f.call(kVmGetState, state) == 0 && state.r32(4) == 0);
  state.w32(0, 40);
  CHECK(f.call(kVmGetState, state) == kEinval);
  Bytes d(8);
  d.w32(0, 3).w32(4, 1);
  CHECK(f.call(kVmDestroy, d) == kEinval);   // pad
  d.w32(4, 0);
  CHECK(f.call(kVmDestroy, d) == 0);
  CHECK(f.call(kVmDestroy, d) == kEinval);   // gone
  CHECK(f.vm_create() == 3);                 // the id is free again
}

void test_bos_and_mmap() {
  Fixture f;
  Bytes a(24);
  a.w64(0, 5000);
  CHECK(f.call(kBoCreate, a) == 0 && a.r64(0) == 8192 && a.r32(16) == 1);
  CHECK(f.bo_create(0) == 0);
  Bytes flags(24);
  flags.w64(0, 4096).w32(8, 4);
  CHECK(f.call(kBoCreate, flags) == kEinval);
  Bytes excl(24);
  excl.w64(0, 4096).w32(12, 9);
  CHECK(f.call(kBoCreate, excl) == kEinval);   // no VM 9
  Bytes pad(24);
  pad.w64(0, 4096).w32(20, 1);
  CHECK(f.call(kBoCreate, pad) == kEinval);
  const uint32_t no_mmap = f.bo_create(4096, kBoNoMmap);
  const uint32_t wb = f.bo_create(3 * 4096, kBoWbMmap);
  CHECK(no_mmap == 2 && wb == 3);
  // mmap offsets.
  Bytes m(16);
  m.w32(0, 1);
  CHECK(f.call(kBoMmapOffset, m) == 0 && m.r64(8) == kMmapOffsetStart);
  const uint64_t first = m.r64(8);
  CHECK(f.call(kBoMmapOffset, m) == 0 && m.r64(8) == first);   // (the same offset again)
  m.w32(0, wb);
  CHECK(f.call(kBoMmapOffset, m) == 0 && m.r64(8) == first + 8192);
  const uint64_t wb_offset = m.r64(8);
  m.w32(0, no_mmap);
  CHECK(f.call(kBoMmapOffset, m) == kEperm);
  m.w32(0, 77);
  CHECK(f.call(kBoMmapOffset, m) == kEnoent);
  m.w32(0, 1).w32(4, 1);
  CHECK(f.call(kBoMmapOffset, m) == kEinval);
  PanthorMmapTarget t;
  CHECK(f.file->mmap_target(first, 8192, true, &t) == 0 && t.physical == f.file->bo_bus_address(1) && !t.write_back && !t.device_memory);
  CHECK(f.file->mmap_target(first + 4096, 4096, true, &t) == 0 && t.physical == f.file->bo_bus_address(1) + 4096);
  CHECK(f.file->mmap_target(first + 4096, 8192, true, &t) == kEinval);   // past the BO
  CHECK(f.file->mmap_target(wb_offset, 4096, false, &t) == 0 && t.write_back);
  CHECK(f.file->mmap_target(first + 100, 4096, false, &t) == kEinval);
  CHECK(f.file->mmap_target(0x1000, 4096, false, &t) == kEinval);
  // QUERY_INFO.
  Bytes qi(16);
  qi.w32(0, wb).w32(12, 0xFFFF);
  CHECK(f.call(kBoQueryInfo, qi) == 0 && qi.r32(4) == 0 && qi.r32(8) == kBoWbMmap && qi.r32(12) == 0);
  qi.w32(0, 99);
  CHECK(f.call(kBoQueryInfo, qi) == kEnoent);
  // SET_LABEL: a string, one of 4095 bytes, one without a NUL in 4096, a bad pointer, a clear.
  std::string label = "vertex buffer";
  std::vector<uint8_t> text(label.begin(), label.end());
  text.push_back(0);
  Bytes l(16);
  l.w32(0, 1).w64(8, f.host.place(text));
  CHECK(f.call(kBoSetLabel, l) == 0);
  std::vector<uint8_t> longest(4096, 'x');
  longest[4095] = 0;
  l.w64(8, f.host.place(longest));
  CHECK(f.call(kBoSetLabel, l) == 0);
  std::vector<uint8_t> too_long(4200, 'y');
  l.w64(8, f.host.place(too_long));
  CHECK(f.call(kBoSetLabel, l) == kEinval);
  l.w64(8, Host::kBase + Host::kBytes - 8);   // runs off the end of the caller's memory before a NUL
  for (uint32_t i = 8; i > 0; --i) f.host.memory[Host::kBytes - i] = 'z';
  CHECK(f.call(kBoSetLabel, l) == kEfault);
  l.w64(8, 0);
  CHECK(f.call(kBoSetLabel, l) == 0);
  l.w32(0, 50);
  CHECK(f.call(kBoSetLabel, l) == kEnoent);
  // BO_SYNC: checked as a whole before any cache is touched.
  Bytes sync(16);
  f.array(sync, 0, {Bytes(24).w32(0, 1).w32(4, 0).w64(8, 10).w64(16, 100), Bytes(24).w32(0, wb).w32(4, 1).w64(8, 0).w64(16, 3 * 4096)});
  CHECK(f.call(kBoSync, sync) == 0);
  f.array(sync, 0, {Bytes(24).w32(0, 1).w32(4, 2)});
  CHECK(f.call(kBoSync, sync) == kEinval);
  f.array(sync, 0, {Bytes(24).w32(0, 1).w64(8, 4096).w64(16, 8192)});
  CHECK(f.call(kBoSync, sync) == kEinval);
  f.array(sync, 0, {Bytes(24).w32(0, 66)});
  CHECK(f.call(kBoSync, sync) == kEnoent);
  f.array(sync, 0, {Bytes(24).w32(0, 1)}, 16);   // stride below the structure
  CHECK(f.call(kBoSync, sync) == kEinval);
  // GEM_CLOSE.
  CHECK(f.file->close_bo(1) == 0 && f.file->close_bo(1) == kEinval);
  CHECK(f.file->mmap_target(first, 4096, false, &t) == kEinval);
  CHECK(f.bo_create(4096) == 1);   // (the handle is reused)
  CHECK(f.file->bo_count() == 3);
}

void test_vm_bind() {
  Fixture f;
  const uint32_t vm = f.vm_create();
  const uint32_t bo = f.bo_create(16 * 4096);
  MaliCsfVm* gpu = f.device.vm(f.file->device_vm(vm));
  CHECK(gpu != nullptr);
  const uint64_t bus = f.file->bo_bus_address(bo);
  const uint64_t va = 0x10'0000'0000ull;
  // Map 16 pages.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap | kBindMapNoExec, bo, 0, va, 16 * 4096)}) == 0);
  CHECK(gpu->translate(va) && *gpu->translate(va) == bus && *gpu->translate(va + 15 * 4096) == bus + 15 * 4096);
  CHECK(f.file->mapping_count(vm) == 1);
  // Unmap the middle: two mappings stay, the hole is gone from the page tables.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeUnmap, 0, 0, va + 4 * 4096, 4 * 4096)}) == 0);
  CHECK(f.file->mapping_count(vm) == 2);
  CHECK(!gpu->translate(va + 4 * 4096) && !gpu->translate(va + 7 * 4096));
  CHECK(*gpu->translate(va + 3 * 4096) == bus + 3 * 4096 && *gpu->translate(va + 8 * 4096) == bus + 8 * 4096);
  // A map over the end of the first piece and into the hole replaces what was there (read-only now).
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap | kBindMapReadOnly, bo, 10 * 4096, va + 2 * 4096, 4 * 4096)}) == 0);
  CHECK(f.file->mapping_count(vm) == 3);
  CHECK(*gpu->translate(va + 2 * 4096) == bus + 10 * 4096 && *gpu->translate(va + 5 * 4096) == bus + 13 * 4096);
  CHECK(*gpu->translate(va + 1 * 4096) == bus + 1 * 4096 && !gpu->translate(va + 6 * 4096));
  // Unmapping a range with nothing in it is fine.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeUnmap, 0, 0, va + 0x100000, 4096)}) == 0);
  // The checks.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, bo, 0, va + 1, 4096)}) == kEinval);                 // unaligned VA
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, bo, 0, va, 0)}) == kEinval);                        // empty
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, bo, 15 * 4096, va, 2 * 4096)}) == kEinval);         // past the BO
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, 9, 0, va, 4096)}) == kEinval);                      // no such BO
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap | (1u << 4), bo, 0, va, 4096)}) == kEinval);         // unknown flag
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, bo, 0, gpu->layout().user, 4096)}) == kEinval);     // the kernel range
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeUnmap, bo, 0, va, 4096)}) == kEinval);                   // a BO on an unmap
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeUnmap | kBindMapReadOnly, 0, 0, va, 4096)}) == kEinval);
  CHECK(f.bind(vm, {Fixture::bind_op(3u << 28, 0, 0, va, 4096)}) == kEinval);                          // unknown type
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeSyncOnly, 0, 0, 0, 0)}) == kEinval);                     // sync-only needs ASYNC
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, bo, 0, va, 4096)}, 2) == kEinval);                  // unknown bind flag
  CHECK(f.bind(55, {Fixture::bind_op(kBindTypeMap, bo, 0, va, 4096)}) == kEinval);                     // no such VM
  // Syncs on a synchronous bind.
  Bytes op = Fixture::bind_op(kBindTypeUnmap, 0, 0, va, 4096);
  f.host.syncobjs[5];
  f.array(op, 32, {Bytes(16).w32(0, kSyncSignal).w32(4, 5)});
  CHECK(f.bind(vm, {op}) == kEinval);
  // An exclusive BO maps only into its VM.
  const uint32_t other = f.vm_create();
  const uint32_t mine = f.bo_create(4096, 0, other);
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, mine, 0, va + 0x200000, 4096)}) == kEinval);
  CHECK(f.bind(other, {Fixture::bind_op(kBindTypeMap, mine, 0, va, 4096)}) == 0);
  // A closed BO stays mapped (the mapping holds it); the VM's destruction drops the last reference.
  CHECK(f.file->close_bo(bo) == 0);
  CHECK(*gpu->translate(va + 2 * 4096) == bus + 10 * 4096);
  Bytes d(8);
  d.w32(0, vm);
  CHECK(f.call(kVmDestroy, d) == 0);
  CHECK(f.file->bo_count() == 1);
}

void test_sparse_and_block_split() {
  Fixture f;
  const uint32_t vm = f.vm_create();
  MaliCsfVm* gpu = f.device.vm(f.file->device_vm(vm));
  const uint64_t va = 0x20'0000'0000ull;   // (2 MiB aligned)
  // Sparse needs NOEXEC and no BO.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap | kBindMapSparse, 0, 0, va, 4u << 20)}) == kEinval);
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap | kBindMapSparse | kBindMapNoExec, 1, 0, va, 4u << 20)}) == kEinval);
  // 4 MiB + 8 KiB sparse: two blocks and two pages, all on the one dummy object.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap | kBindMapSparse | kBindMapNoExec, 0, 0, va, (4u << 20) + 8192)}) == 0);
  const uint64_t dummy = *gpu->translate(va);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(gpu->entry_for(va, &entry, &level) && level == 2);   // a 2 MiB block
  CHECK(*gpu->translate(va + (2u << 20)) == dummy && *gpu->translate(va + (4u << 20) + 4096) == dummy + 4096);
  // Unmapping one page inside a block: the block goes and the rest of the range comes back as pages and blocks.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeUnmap, 0, 0, va + 0x1000, 0x1000)}) == 0);
  CHECK(f.file->mapping_count(vm) == 2);
  CHECK(!gpu->translate(va + 0x1000));
  CHECK(gpu->translate(va) && *gpu->translate(va + 0x2000) == dummy + 0x2000 && *gpu->translate(va + (2u << 20)) == dummy);
  CHECK(gpu->entry_for(va + (2u << 20), &entry, &level) && level == 2);
  // The VM is still usable.
  Bytes state(8);
  state.w32(0, vm);
  CHECK(f.call(kVmGetState, state) == 0 && state.r32(4) == 0);
}

void test_async_bind() {
  Fixture f;
  const uint32_t vm = f.vm_create();
  const uint32_t bo = f.bo_create(4096);
  MaliCsfVm* gpu = f.device.vm(f.file->device_vm(vm));
  const uint64_t va = 0x30'0000'0000ull;
  f.host.syncobjs[7];
  f.host.syncobjs[8];
  // A map waiting for a fence that another thread signals, signalling syncobj 7 point 3 (a timeline).
  auto pending = SharedPointer<hardware::driver::FenceTimeline>::make(f.board.arena);
  const uint64_t n = pending->create();
  f.host.syncobjs[8][0] = PanthorFence{pending, n};
  Bytes op = Fixture::bind_op(kBindTypeMap, bo, 0, va, 4096);
  f.array(op, 32, {Bytes(16).w32(0, kSyncHandleSyncobj).w32(4, 8), Bytes(16).w32(0, kSyncSignal | kSyncHandleTimeline).w32(4, 7).w64(8, 3)});
  std::atomic<bool> go{false};
  std::thread signaller([&] {
    while (!go.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    pending->signal(n);
  });
  go = true;
  CHECK(f.bind(vm, {op}, kBindAsync) == 0);
  signaller.join();
  CHECK(gpu->translate(va) && *gpu->translate(va) == f.file->bo_bus_address(bo));
  CHECK(f.host.syncobjs[7].count(3) == 1);
  PanthorFence done = f.host.syncobjs[7][3];
  CHECK(done.timeline && done.timeline->wait(done.value, 0) == hardware::driver::FenceStatus::Done);
  // A wait on a syncobj with no fence fails the call with the DRM core's error; an unknown syncobj on a signal is EINVAL.
  Bytes miss = Fixture::bind_op(kBindTypeSyncOnly, 0, 0, 0, 0);
  f.array(miss, 32, {Bytes(16).w32(0, kSyncHandleSyncobj).w32(4, 7)});
  CHECK(f.bind(vm, {miss}, kBindAsync) == -22);
  f.array(miss, 32, {Bytes(16).w32(0, kSyncSignal).w32(4, 99)});
  CHECK(f.bind(vm, {miss}, kBindAsync) == kEinval);
  // Bad sync ops: an unknown flag, an unknown handle type, a binary syncobj with a point.
  f.array(miss, 32, {Bytes(16).w32(0, kSyncSignal | (1u << 8)).w32(4, 7)});
  CHECK(f.bind(vm, {miss}, kBindAsync) == kEinval);
  f.array(miss, 32, {Bytes(16).w32(0, kSyncSignal | 2).w32(4, 7)});
  CHECK(f.bind(vm, {miss}, kBindAsync) == kEinval);
  f.array(miss, 32, {Bytes(16).w32(0, kSyncSignal).w32(4, 7).w64(8, 1)});
  CHECK(f.bind(vm, {miss}, kBindAsync) == kEinval);
  // A sync-only op: a point that signals at once; it needs a sync and nothing else.
  f.array(miss, 32, {Bytes(16).w32(0, kSyncSignal).w32(4, 8)});
  CHECK(f.bind(vm, {miss}, kBindAsync) == 0);
  CHECK(f.host.syncobjs[8][0].timeline && f.host.syncobjs[8][0].timeline->finished(f.host.syncobjs[8][0].value));
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeSyncOnly, 0, 0, 0, 0)}, kBindAsync) == kEinval);
  Bytes stray = Fixture::bind_op(kBindTypeSyncOnly, 0, 0, va, 0);
  f.array(stray, 32, {Bytes(16).w32(0, kSyncSignal).w32(4, 8)});
  CHECK(f.bind(vm, {stray}, kBindAsync) == kEinval);
  // A failed asynchronous map (no memory for the page tables of a new region): the VM becomes unusable, the fence fails, the call succeeds.
  Bytes fail = Fixture::bind_op(kBindTypeMap, bo, 0, 0x7F'0000'0000ull, 4096);
  f.array(fail, 32, {Bytes(16).w32(0, kSyncSignal).w32(4, 8)});
  f.board.arena.fail_after(0, true);   // (device memory only: the page tables of the new region)
  const int r = f.bind(vm, {fail}, kBindAsync);
  f.board.arena.clear_failures();
  CHECK(r == 0);
  PanthorFence failed = f.host.syncobjs[8][0];
  CHECK(failed.timeline && failed.timeline->wait(failed.value, 0) == hardware::driver::FenceStatus::Failed);
  Bytes state(8);
  state.w32(0, vm);
  CHECK(f.call(kVmGetState, state) == 0 && state.r32(4) == 1);
  CHECK(f.device.vm_unusable(f.file->device_vm(vm)));
  // MAP refused from now on, UNMAP still accepted.
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeMap, bo, 0, va + 0x10000, 4096)}) == kEinval);
  CHECK(f.bind(vm, {Fixture::bind_op(kBindTypeUnmap, 0, 0, va, 4096)}) == 0 && !gpu->translate(va));
}

void test_groups_and_submit() {
  Fixture f;
  const uint32_t vm = f.vm_create();
  // Priorities.
  CHECK(f.group_create(vm, 2) == 0);
  Bytes g(56);
  f.array(g, 0, {Bytes(8).w8(0, 1).w32(4, 4096)});
  g.w8(16, 4).w8(17, 4).w8(18, 1).w8(19, 2).w64(24, 0x50005).w64(32, 0x50005).w64(40, 1).w32(48, vm);
  CHECK(f.call(kGroupCreate, g) == kEacces);
  g.w8(19, 4);
  CHECK(f.call(kGroupCreate, g) == kEinval);
  g.w8(19, 1).w32(20, 1);
  CHECK(f.call(kGroupCreate, g) == kEinval);   // pad
  g.w32(20, 0);
  f.array(g, 0, {Bytes(8).w8(0, 1).w8(2, 1).w32(4, 4096)});
  CHECK(f.call(kGroupCreate, g) == kEinval);   // queue pad
  f.array(g, 0, {Bytes(8).w8(0, 1).w32(4, 4096)}, 4);
  CHECK(f.call(kGroupCreate, g) == kEinval);   // stride below the structure
  f.array(g, 0, {Bytes(12).w8(0, 1).w32(4, 4096).w32(8, 5)});
  CHECK(f.call(kGroupCreate, g) == kE2big);    // non-zero excess of a newer structure
  f.array(g, 0, {Bytes(12).w8(0, 1).w32(4, 4096)});
  CHECK(f.call(kGroupCreate, g) == 0 && g.r32(52) == 1);   // zero excess is fine
  f.array(g, 0, {Bytes(8).w8(0, 1).w32(4, 3000)});
  CHECK(f.call(kGroupCreate, g) == kEinval);   // ring size
  f.array(g, 0, {});
  CHECK(f.call(kGroupCreate, g) == kEinval);   // no queue
  f.array(g, 0, {Bytes(8).w8(0, 1).w32(4, 4096)});
  g.w64(24, 0x80000);
  CHECK(f.call(kGroupCreate, g) == kEinval);   // a core outside SHADER_PRESENT
  g.w64(24, 0x50005).w32(48, 30);
  CHECK(f.call(kGroupCreate, g) == kEinval);   // no such VM
  const uint32_t group = f.group_create(vm, 1, 2);
  CHECK(group == 2);
  Bytes st(16);
  st.w32(0, group);
  CHECK(f.call(kGroupGetState, st) == 0 && st.r32(4) == 0 && st.r32(8) == 0);
  st.w32(0, 99);
  CHECK(f.call(kGroupGetState, st) == kEinval);

  // GROUP_SUBMIT: one job that signals syncobj 1, a sync-only job on queue 1 that waits for syncobj 1 at once, then a job on queue 0.
  f.host.syncobjs[1];
  f.host.syncobjs[2];
  auto submit = [&](std::vector<Bytes> jobs) {
    Bytes s(24);
    s.w32(0, group);
    f.array(s, 8, jobs);
    return f.call(kGroupSubmit, s);
  };
  auto job = [&](uint32_t queue, uint32_t size, uint64_t addr, std::vector<Bytes> syncs) {
    Bytes j(kQueueSubmitBytes);
    j.w32(0, queue).w32(4, size).w64(8, addr).w32(16, 0x55);
    f.array(j, 24, syncs);
    return j;
  };
  const uint64_t stream = 0x40'0000'0000ull;
  CHECK(submit({job(0, 0x100, stream, {Bytes(16).w32(0, kSyncSignal).w32(4, 1)})}) == 0);
  CHECK(f.host.syncobjs[1].count(0) == 1);
  PanthorFence first = f.host.syncobjs[1][0];
  CHECK(first.timeline && first.value == 1 && !first.timeline->finished(1));
  f.device.service();   // (the group goes resident)
  const uint32_t device_group = f.file->device_group(group);
  const int32_t slot = f.device.scheduler()->slot_of(device_group);
  CHECK(slot >= 0);
  // Within one submit: a sync-only job signals syncobj 2; the next job waits for that very point (the earlier job's fence, done at once).
  CHECK(submit({job(1, 0, 0, {Bytes(16).w32(0, kSyncSignal).w32(4, 2)}), job(1, 0, 0, {Bytes(16).w32(0, kSyncHandleSyncobj).w32(4, 2)})}) == 0);
  CHECK(f.host.syncobjs[2][0].timeline && f.host.syncobjs[2][0].timeline->finished(f.host.syncobjs[2][0].value));
  // Checks.
  CHECK(submit({job(2, 0x100, stream, {})}) == kEinval);         // no queue 2
  CHECK(submit({job(0, 0x104, stream, {})}) == kEinval);         // size not a multiple of 8
  CHECK(submit({job(0, 0x100, stream + 8, {})}) == kEinval);     // address not 64-byte aligned
  CHECK(submit({job(0, 0, stream, {})}) == kEinval);             // address without size
  CHECK(submit({job(0, 0x100, stream, {Bytes(16).w32(0, kSyncSignal).w32(4, 40)})}) == kEinval);   // no such syncobj to signal
  CHECK(submit({job(0, 0x100, stream, {Bytes(16).w32(0, 0).w32(4, 40)})}) == -2);                  // the DRM core's answer for the wait
  Bytes padded = job(0, 0x100, stream, {});
  padded.w32(20, 1);
  CHECK(submit({padded}) == kEinval);
  Bytes nobody(24);
  nobody.w32(0, 77);
  CHECK(f.call(kGroupSubmit, nobody) == kEinval);
  // A job that waits for the first one (still running): the ioctl waits until the firmware finished it.
  std::atomic<bool> done{false};
  std::thread gpu([&] {
    // The firmware finishes job 1: the seqno in the sync object, SYNC_UPDATE on the JOB IRQ, the device's work.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    DeviceQueueInfo info;
    if (f.device.queue_info(device_group, 0, &info) == Status::Ok) {
      const uint64_t one = 1;
      (void)info.sync.subview(0, 8).copy_from(bytes_of(one));
      f.board.raise_csg_event(static_cast<uint32_t>(slot), 1u << 28);
      f.device.service();
    }
    done = true;
  });
  CHECK(submit({job(0, 0x100, stream, {Bytes(16).w32(0, 0).w32(4, 1), Bytes(16).w32(0, kSyncSignal).w32(4, 1)})}) == 0);
  gpu.join();
  CHECK(done.load());
  CHECK(f.host.syncobjs[1][0].value == 2);
  CHECK(first.timeline->wait(first.value, 0) == hardware::driver::FenceStatus::Done);
  // GROUP_DESTROY.
  Bytes d(8);
  d.w32(0, group);
  CHECK(f.call(kGroupDestroy, d) == 0);
  CHECK(f.call(kGroupDestroy, d) == kEinval);
  CHECK(f.file->device_group(group) == 0);
}

void test_vm_destroy_with_group() {
  Fixture f;
  const uint32_t vm = f.vm_create();
  const uint32_t group = f.group_create(vm);
  const uint32_t device_vm = f.file->device_vm(vm);
  Bytes d(8);
  d.w32(0, vm);
  CHECK(f.call(kVmDestroy, d) == 0);
  // The device VM lives on for the group, and goes with it.
  CHECK(f.device.vm(device_vm) != nullptr);
  Bytes g(8);
  g.w32(0, group);
  CHECK(f.call(kGroupDestroy, g) == 0);
  CHECK(f.device.vm(device_vm) == nullptr);
}

void test_heaps() {
  Fixture f;
  const uint32_t vm = f.vm_create();
  Bytes h(40);
  h.w32(0, vm).w32(4, 1).w32(8, 128 * 1024).w32(12, 4).w32(16, 2);
  CHECK(f.call(kTilerHeapCreate, h) == 0);
  CHECK((h.r32(20) >> 16) == vm && h.r64(24) != 0 && h.r64(32) != 0);
  const uint32_t handle = h.r32(20);
  Bytes bad(40);
  bad.w32(0, vm).w32(4, 1).w32(8, 4096).w32(12, 4);
  CHECK(f.call(kTilerHeapCreate, bad) == kEinval);   // chunk below 128 KiB
  bad.w32(0, 9).w32(8, 128 * 1024);
  CHECK(f.call(kTilerHeapCreate, bad) == kEinval);   // no such VM
  Bytes d(8);
  d.w32(0, handle).w32(4, 1);
  CHECK(f.call(kTilerHeapDestroy, d) == kEinval);
  d.w32(4, 0);
  CHECK(f.call(kTilerHeapDestroy, d) == 0);
  CHECK(f.call(kTilerHeapDestroy, d) == kEinval);
  d.w32(0, (31u << 16) | 1);
  CHECK(f.call(kTilerHeapDestroy, d) == kEinval);
}

void test_user_mmio() {
  Fixture f;
  Listener listener;
  f.device.set_user_mmio_listener(&listener);
  PanthorMmapTarget t;
  CHECK(f.file->user_mmio_offset() == kUserMmioOffset64);
  CHECK(f.file->mmap_target(kUserMmioOffset64, 4096, false, &t) == 0);
  CHECK(t.user_mmio && t.device_memory && t.read_only && t.physical == FakeMaliCsfBoard::kMmioBase + kLatestFlushOffset);
  CHECK(f.file->mmap_target(kUserMmioOffset64, 4096, true, &t) == kEinval);
  CHECK(f.file->mmap_target(kUserMmioOffset64, 8192, false, &t) == kEinval);
  // 15.2 step 1: the mapper is told before the suspend; while suspended the dummy page answers (first word 1).
  CHECK(f.device.suspend() == Status::Ok);
  CHECK(listener.calls == 1);
  CHECK(f.file->mmap_target(kUserMmioOffset64, 4096, false, &t) == 0 && !t.device_memory);
  CHECK(f.board.arena.is_device_memory(hardware::driver::dma_pointer(t.physical)) && *hardware::driver::dma_pointer(t.physical) == 1);
  // Step 7: told again after the resume, and the register page is back.
  CHECK(f.device.resume() == Status::Ok);
  CHECK(listener.calls == 2);
  CHECK(f.file->mmap_target(kUserMmioOffset64, 4096, false, &t) == 0 && t.device_memory);
  // SET_USER_MMIO_OFFSET: only the two offsets of 17.
  Bytes o(8);
  o.w64(0, 12345);
  CHECK(f.call(kSetUserMmioOffset, o) == kEinval);
  o.w64(0, kUserMmioOffset32);
  CHECK(f.call(kSetUserMmioOffset, o) == 0 && f.file->user_mmio_offset() == kUserMmioOffset32);
  CHECK(f.file->mmap_target(kUserMmioOffset64, 4096, false, &t) == kEinval);
  CHECK(f.file->mmap_target(kUserMmioOffset32, 4096, false, &t) == 0 && t.user_mmio);
  // A 32-bit process starts at the 32-bit offset.
  PanthorFileConfig c;
  c.device = &f.device;
  c.host = &f.host;
  c.compat32 = true;
  MaliCsfPanthorFile compat(c);
  CHECK(compat.user_mmio_offset() == kUserMmioOffset32);
  f.device.set_user_mmio_listener(nullptr);
}

// Everything of a file goes when it closes; and an allocation failure at each step of a busy file's life leaves nothing behind either.
void test_close_releases_everything() {
  for (uint32_t fail = 0; fail < 40; ++fail) {
    FakeMaliCsfBoard board;
    {
      MaliCsfDevice device;
      CHECK(device.start(board.config()) == Status::Ok);
      device.set_autosuspend(false);
      Host host;
      PanthorFileConfig c;
      c.device = &device;
      c.host = &host;
      {
        MaliCsfPanthorFile file(c);
        board.arena.fail_after(fail);
        auto run = [&](uint32_t nr, Bytes& a) {
          const uint64_t at = host.place(a.b);
          const int r = file.ioctl_user(ioctl_request(kIocRead | kIocWrite, static_cast<uint32_t>(a.b.size()), nr), at);
          a.b = host.read(at, a.b.size());
          return r;
        };
        Bytes v(16);
        const bool vm_ok = run(kVmCreate, v) == 0;
        Bytes b(24);
        b.w64(0, 8192);
        const bool bo_ok = run(kBoCreate, b) == 0;
        if (vm_ok && bo_ok) {
          Bytes op = Fixture::bind_op(kBindTypeMap, b.r32(16), 0, 0x10'0000'0000ull, 8192);
          std::vector<uint8_t> ops = op.b;
          Bytes bind(24);
          bind.w32(0, v.r32(4)).w32(8, kVmBindOpBytes).w32(12, 1).w64(16, host.place(ops));
          (void)run(kVmBind, bind);
          Bytes g(56);
          std::vector<uint8_t> q = Bytes(8).w8(0, 1).w32(4, 4096).b;
          g.w32(0, 8).w32(4, 1).w64(8, host.place(q));
          g.w8(16, 4).w8(17, 4).w8(18, 1).w8(19, 1).w64(24, 0x50005).w64(32, 0x50005).w64(40, 1).w32(48, v.r32(4));
          (void)run(kGroupCreate, g);
          Bytes h(40);
          h.w32(0, v.r32(4)).w32(4, 1).w32(8, 128 * 1024).w32(12, 2).w32(16, 1);
          (void)run(kTilerHeapCreate, h);
          Bytes sp = Fixture::bind_op(kBindTypeMap | kBindMapSparse | kBindMapNoExec, 0, 0, 0x20'0000'0000ull, 4096);
          std::vector<uint8_t> sops = sp.b;
          bind.w64(16, host.place(sops));
          (void)run(kVmBind, bind);
        }
        board.arena.clear_failures();
      }
      device.stop();
    }
    CHECK(released(board));
  }
}

}  // namespace

int main() {
  test_ioctl_plan();
  test_dev_query();
  test_timestamp_info();
  test_vms();
  test_bos_and_mmap();
  test_vm_bind();
  test_sparse_and_block_split();
  test_async_bind();
  test_groups_and_submit();
  test_vm_destroy_with_group();
  test_heaps();
  test_user_mmio();
  test_close_releases_everything();
  if (failures) {
    printf("MaliCsfPanthorTest: %d failures\n", failures);
    return 1;
  }
  printf("MaliCsfPanthorTest: all passed\n");
  return 0;
}
