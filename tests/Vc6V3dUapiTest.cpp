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

// The kernel-to-user interface of docs/Hardware/Broadcom/VideoCoreVIandVII.md section 17 (Vc6V3dUapi) on Vc6V3dDevice against the job model of
// FakeVc6V3dGpu.hpp, with a fake process memory for the user pointers: the ioctl entry (zero-extension, truncation, authentication), every
// GET_PARAM, the buffer ioctls and their handles, WAIT_BO's timeout write-back, SUBMIT_CL/TFU/CSD/CPU with their buffers' implicit waits, the
// multisync extension and its wait stage, the CPU-job extensions (split over several device jobs past 32 queries), syncobjs, the performance
// monitor ioctls with per-file ownership, the reset counters, a full queue, and the error code of every refusal the section lists.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVc6V3dGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dUapi.hpp"

using namespace hardware::vc6_v3d;
using namespace hardware::vc6_v3d::uapi;
using drivertest::FakeVc6V3dBoard;
using G = drivertest::FakeVc6V3dGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A process's memory: one block at kBase; anything outside it faults.
class UserMemory final : public IVc6V3dUserMemory {
 public:
  static constexpr uint64_t kBase = 0x7f0000000000ull;
  bool read(uint64_t address, ByteView out) override {
    if (!inside(address, out.size())) return false;
    if (out.size()) memcpy(out.data(), bytes_.data() + (address - kBase), out.size());
    return true;
  }
  bool write(uint64_t address, ConstByteView in) override {
    if (!inside(address, in.size())) return false;
    if (in.size()) memcpy(bytes_.data() + (address - kBase), in.data(), in.size());
    return true;
  }
  template <class T>
  uint64_t put(const T& value) {
    const uint64_t at = (used_ + 7) & ~uint64_t{7};
    used_ = at + sizeof(T);
    memcpy(bytes_.data() + at, &value, sizeof(T));
    return kBase + at;
  }
  template <class T>
  uint64_t put_array(const std::vector<T>& values) {
    const uint64_t at = (used_ + 7) & ~uint64_t{7};
    used_ = at + sizeof(T) * values.size() + 8;
    if (!values.empty()) memcpy(bytes_.data() + at, values.data(), sizeof(T) * values.size());
    return kBase + at;
  }
  template <class T>
  T get(uint64_t address) const {
    T value;
    memcpy(&value, bytes_.data() + (address - kBase), sizeof(T));
    return value;
  }
  static constexpr uint64_t kFaulting = 0x1000;   // an address the process cannot reach

 private:
  bool inside(uint64_t address, uint64_t size) const {
    return address >= kBase && address - kBase <= bytes_.size() && size <= bytes_.size() - (address - kBase);
  }
  std::vector<uint8_t> bytes_ = std::vector<uint8_t>(1u << 20);
  uint64_t used_ = 0;
};

struct Rig {
  FakeVc6V3dBoard board;
  Vc6V3dDevice device;
  UniquePointer<Vc6V3dDrm> drm;
  UniquePointer<Vc6V3dFile> file, other;
  UserMemory user;
  explicit Rig(uint32_t version, bool authenticated = true) : board(version) {
    CHECK(device.start(board.config(chip_for(board.device))) == Vc6V3dDevice::StartError::None);
    drm = UniquePointer<Vc6V3dDrm>::make(board.arena, board.arena, device);
    file = drm->open(authenticated);
    other = drm->open(true);
  }
  ~Rig() {
    file.reset();
    other.reset();
    drm.reset();
    device.stop();
  }
  template <class T>
  int32_t call(uint32_t nr, T& argument, Vc6V3dFile* f = nullptr) {
    return (f ? f : file.get())->ioctl(nr, bytes_of(argument), user);
  }
  uint32_t create(uint32_t size, Vc6V3dFile* f = nullptr) {
    CreateBo c = {};
    c.size = size;
    CHECK(call(kIoctlCreateBo, c, f) == 0);
    return c.handle;
  }
  uint32_t offset_of(uint32_t handle, Vc6V3dFile* f = nullptr) {
    GetBoOffset g = {handle, 0};
    CHECK(call(kIoctlGetBoOffset, g, f) == 0);
    return g.offset;
  }
  ByteView view(uint32_t handle, Vc6V3dFile* f = nullptr) {
    SharedPointer<Vc6V3dBufferObject> b = (f ? f : file.get())->lookup(handle);
    return b ? b->buffer().view() : ByteView();
  }
  uint32_t syncobj(bool signaled = false, Vc6V3dFile* f = nullptr) {
    uint32_t h = 0;
    CHECK((f ? f : file.get())->syncobj_create(signaled ? Vc6V3dFile::kSyncobjCreateSignaled : 0, &h) == 0);
    return h;
  }
  Vc6V3dSyncState state(uint32_t syncobj) {
    Vc6V3dSyncState s;
    CHECK(file->syncobj_state(syncobj, &s) == 0);
    return s;
  }
  bool clean() const {
    const std::vector<std::string> v = board.gpu.violations();
    for (const std::string& line : v) printf("  violation: %s\n", line.c_str());
    return v.empty();
  }
};

void put32(ByteView v, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) v[offset + i] = uint8_t(value >> (8 * i));
}
uint32_t get32(ByteView v, uint64_t offset) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) value |= uint32_t(v[offset + i]) << (8 * i);
  return value;
}
uint64_t get64(ByteView v, uint64_t offset) { return uint64_t(get32(v, offset)) | uint64_t(get32(v, offset + 4)) << 32; }
void put64(ByteView v, uint64_t offset, uint64_t value) {
  put32(v, offset, uint32_t(value));
  put32(v, offset + 4, uint32_t(value >> 32));
}

// A frame's buffers: control lists, tile allocation and state, and a render target.
struct Frame {
  uint32_t cl = 0, tiles = 0, state = 0, target = 0;
  uint64_t handles = 0;   // user array of the four handles
};
Frame make_frame(Rig& r) {
  Frame f;
  f.cl = r.create(16384);
  f.tiles = r.create(64 * 1024);
  f.state = r.create(64 * 1024);
  f.target = r.create(4096);
  f.handles = r.user.put_array(std::vector<uint32_t>{f.cl, f.tiles, f.state, f.target});
  return f;
}
SubmitCl cl_submit(Rig& r, const Frame& f, bool bin = true) {
  SubmitCl s = {};
  const uint32_t cl = r.offset_of(f.cl);
  if (bin) {
    s.bcl_start = cl;
    s.bcl_end = cl + 64;
    s.qma = r.offset_of(f.tiles);
    s.qms = 64 * 1024;
    s.qts = r.offset_of(f.state);
  }
  s.rcl_start = cl + 8192;
  s.rcl_end = cl + 8192 + 96;
  s.bo_handles = f.handles;
  s.bo_handle_count = 4;
  return s;
}

// --- the ioctl entry

void test_entry() {
  Rig r(71);
  // A shorter argument is zero-extended (the missing `value` reads 0), and only the caller's bytes come back.
  uint8_t shortened[8] = {};
  put32(ByteView(shortened), 0, kParamSupportsCpuQueue);
  CHECK(r.file->ioctl(kIoctlGetParam, ByteView(shortened), r.user) == 0);
  CHECK(get32(ByteView(shortened), 4) == 0);   // (pad; the value lies past the caller's 8 bytes)
  // A longer argument: the extra bytes are left alone.
  uint8_t longer[24] = {};
  put32(ByteView(longer), 0, kParamSupportsCpuQueue);
  put64(ByteView(longer), 16, 0x1234);
  CHECK(r.file->ioctl(kIoctlGetParam, ByteView(longer), r.user) == 0);
  CHECK(get64(ByteView(longer), 8) == 1 && get64(ByteView(longer), 16) == 0x1234);
  // Unknown numbers.
  CHECK(r.file->ioctl(kIoctlCount, ByteView(longer), r.user) == -kEinval);
  CHECK(r.file->ioctl(0x40, ByteView(longer), r.user) == -kEinval);
  // An unauthenticated client may not submit (17.1 "Auth"), but may do the rest.
  Rig u(71, false);
  SubmitCl s = {};
  CHECK(u.call(kIoctlSubmitCl, s) == -kEacces);
  SubmitTfu t = {};
  CHECK(u.call(kIoctlSubmitTfu, t) == -kEacces);
  SubmitCsd c = {};
  CHECK(u.call(kIoctlSubmitCsd, c) == -kEacces);
  SubmitCpu p = {};
  CHECK(u.call(kIoctlSubmitCpu, p) == -kEacces);
  CHECK(u.create(4096) != 0);
  CHECK(strcmp(Vc6V3dDrm::kDriverName, "v3d") == 0);
}

// --- GET_PARAM (17.3)

void test_params() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    const Vc6V3dIdentity& id = r.device.identity();
    const uint32_t expected[] = {r.board.gpu.hw.hub.read32(0x004), id.hub_ident1, id.hub_ident2, id.hub_ident3,
                                 id.core_ident0, id.core_ident1, id.core_ident2};
    // Let the device power down; the register parameters power it up for the read.
    for (int i = 0; i < 20; ++i) {
      r.board.time.delay_us(10'000);
      r.device.poll();
    }
    CHECK(!r.device.powered());
    for (uint32_t p = kParamUifcfg; p <= kParamCoreIdent2; ++p) {
      GetParam g = {p, 0, 0};
      CHECK(r.call(kIoctlGetParam, g) == 0);
      CHECK(g.value == expected[p]);
      g.value = 1;   // the input value must be 0 for these
      CHECK(r.call(kIoctlGetParam, g) == -kEinval);
    }
    CHECK(r.device.powered());
    auto param = [&](uint32_t p) {
      GetParam g = {p, 0, 0xFFFF};   // (the other parameters ignore the input value)
      CHECK(r.call(kIoctlGetParam, g) == 0);
      return g.value;
    };
    CHECK(param(kParamSupportsTfu) == 1);
    CHECK(param(kParamSupportsCsd) == 1);
    CHECK(param(kParamSupportsCacheFlush) == 1);
    CHECK(param(kParamSupportsPerfmon) == 1);
    CHECK(param(kParamSupportsMultisyncExt) == 1);
    CHECK(param(kParamSupportsCpuQueue) == 1);
    CHECK(param(kParamMaxPerfCounters) == (v == 71 ? 93u : 87u));
    CHECK(param(kParamSupportsSuperPages) == 0);
    CHECK(param(kParamGlobalResetCounter) == 0);
    CHECK(param(kParamContextResetCounter) == 0);
    GetParam bad = {kParamContextResetCounter + 1, 0, 0};
    CHECK(r.call(kIoctlGetParam, bad) == -kEinval);
    GetParam padded = {kParamSupportsTfu, 1, 0};
    CHECK(r.call(kIoctlGetParam, padded) == -kEinval);
  }
  // Below 4.1: no CSD, no monitors, no counter sources.
  Rig old(33);
  GetParam g = {kParamSupportsCsd, 0, 0};
  CHECK(old.call(kIoctlGetParam, g) == 0 && g.value == 0);
  g = {kParamSupportsPerfmon, 0, 0};
  CHECK(old.call(kIoctlGetParam, g) == 0 && g.value == 0);
  g = {kParamMaxPerfCounters, 0, 0};
  CHECK(old.call(kIoctlGetParam, g) == 0 && g.value == 0);
}

// --- CREATE_BO, MMAP_BO, GET_BO_OFFSET, GEM handles

void test_buffers() {
  Rig r(71);
  CreateBo c = {5000, 0, 0, 0};
  CHECK(r.call(kIoctlCreateBo, c) == 0);
  CHECK(c.handle == 1 && c.offset != 0 && c.offset % 4096 == 0);
  SharedPointer<Vc6V3dBufferObject> b = r.file->lookup(c.handle);
  CHECK(b && b->size() == 8192 && b->gpu_address() == c.offset);   // rounded up to the CPU page, zero-filled
  bool zero = true;
  for (const uint8_t byte : b->buffer().view()) zero &= byte == 0;
  CHECK(zero);
  CHECK(r.device.range_mapped(c.offset, 8192, true));
  CreateBo flags = {4096, 1, 0, 0};
  CHECK(r.call(kIoctlCreateBo, flags) == -kEinval);
  CreateBo empty = {0, 0, 0, 0};
  CHECK(r.call(kIoctlCreateBo, empty) == -kEinval);
  const uint32_t second = r.create(4096);
  CHECK(second == 2);

  GetBoOffset o = {second, 0};
  CHECK(r.call(kIoctlGetBoOffset, o) == 0 && o.offset == r.file->lookup(second)->gpu_address());
  GetBoOffset unknown = {77, 0};
  CHECK(r.call(kIoctlGetBoOffset, unknown) == -kEnoent);

  MmapBo m = {c.handle, 0, 0};
  CHECK(r.call(kIoctlMmapBo, m) == 0);
  CHECK(m.offset >= kMmapOffsetBase && m.offset % 4096 == 0);
  MmapBo m2 = {second, 0, 0};
  CHECK(r.call(kIoctlMmapBo, m2) == 0 && m2.offset != m.offset);
  // The two ranges do not overlap.
  CHECK(m2.offset >= m.offset + 8192 || m.offset >= m2.offset + 4096);
  MmapBo mflags = {c.handle, 2, 0};
  CHECK(r.call(kIoctlMmapBo, mflags) == -kEinval);
  MmapBo munknown = {99, 0, 0};
  CHECK(r.call(kIoctlMmapBo, munknown) == -kEnoent);
  uint64_t inside = 0;
  CHECK(r.file->mmap_lookup(m.offset + 4096, 4096, &inside) == b && inside == 4096);
  CHECK(!r.file->mmap_lookup(m.offset + 4096, 8192, &inside));   // past the end
  CHECK(!r.file->mmap_lookup(m.offset, 0, &inside));
  CHECK(!r.other->mmap_lookup(m.offset, 4096, &inside));         // another file has no handle for it

  // PRIME: the same buffer imported into this file is its existing handle; into another file a new one.
  uint32_t handle = 0;
  CHECK(r.file->import_buffer(b, &handle) == 0 && handle == c.handle);
  CHECK(r.other->import_buffer(b, &handle) == 0 && handle == 1);
  CHECK(r.other->mmap_lookup(m.offset, 4096, &inside) == b);
  // GEM_CLOSE: the handle goes, the buffer stays while another handle (or a job) has it; the lowest free handle is reused.
  CHECK(r.file->close_handle(c.handle) == 0);
  CHECK(r.file->close_handle(c.handle) == -kEinval);
  CHECK(!r.file->lookup(c.handle));
  CHECK(r.device.range_mapped(b->gpu_address(), 4096, false));
  CHECK(r.create(4096) == 1);
  const uint32_t address = b->gpu_address();
  b.reset();
  CHECK(r.other->close_handle(1) == 0);
  CHECK(!r.device.range_mapped(address, 4096, false));   // the last reference: unmapped and freed
}

// --- WAIT_BO

void test_wait_bo() {
  Rig r(42);
  Frame f = make_frame(r);
  WaitBo w = {f.target, 0, 1'000'000};
  CHECK(r.call(kIoctlWaitBo, w) == 0 && w.timeout_ns == 1'000'000);   // idle: no time spent
  WaitBo unknown = {99, 0, 0};
  CHECK(r.call(kIoctlWaitBo, unknown) == -kEinval);
  WaitBo padded = {f.target, 1, 0};
  CHECK(r.call(kIoctlWaitBo, padded) == -kEinval);

  r.board.gpu.auto_complete = false;
  SubmitCl s = cl_submit(r, f);
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  WaitBo busy = {f.target, 0, 0};
  CHECK(r.call(kIoctlWaitBo, busy) == -kEtime && busy.timeout_ns == 0);
  busy.timeout_ns = 2'500;   // 3 us after rounding up: the time is spent, nothing left
  CHECK(r.call(kIoctlWaitBo, busy) == -kEtime && busy.timeout_ns == 0);
  r.board.gpu.complete('b');
  r.device.poll();
  r.board.gpu.complete('r');
  r.device.poll();
  busy.timeout_ns = 5'000'000'000ull;
  CHECK(r.call(kIoctlWaitBo, busy) == 0 && busy.timeout_ns <= 5'000'000'000ull);
  CHECK(r.clean());
}

// --- SUBMIT_CL

void test_submit_cl() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    Frame f = make_frame(r);
    const uint32_t out = r.syncobj();
    SubmitCl s = cl_submit(r, f);
    s.out_sync = out;
    CHECK(r.call(kIoctlSubmitCl, s) == 0);
    Vc6V3dSyncState st = r.state(out);
    CHECK(st.kind == Vc6V3dSyncState::Kind::Fence && st.fence.queue == Queue::Render);
    CHECK(r.file->syncobj_wait(out, 1'000'000'000) == 0);
    CHECK(r.board.gpu.started_count('b') == 1 && r.board.gpu.started_count('r') == 1);
    // Every buffer took the submission's last fence.
    for (const uint32_t h : {f.cl, f.tiles, f.state, f.target}) {
      Vc6V3dFence fences[kQueueCount];
      r.file->lookup(h)->fences(fences);
      CHECK(fences[uint32_t(Queue::Render)].value == st.fence.value && fences[uint32_t(Queue::Bin)].value == 0);
    }
    // FLUSH_CACHE: a cache clean after the render job takes the out-sync.
    s.flags = kSubmitClFlushCache;
    CHECK(r.call(kIoctlSubmitCl, s) == 0);
    CHECK(r.state(out).fence.queue == Queue::CacheClean);
    // No bin job for an empty BCL.
    SubmitCl render_only = cl_submit(r, f, false);
    CHECK(r.call(kIoctlSubmitCl, render_only) == 0);
    WaitBo idle = {f.target, 0, 1'000'000'000};
    CHECK(r.call(kIoctlWaitBo, idle) == 0);
    CHECK(r.board.gpu.started_count('b') == 2 && r.board.gpu.started_count('r') == 3);

    // Refusals, in the order the checks run.
    SubmitCl bad = s;
    bad.pad = 1;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);
    bad = s;
    bad.flags = 4;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);
    bad = s;
    bad.out_sync = 999;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEnoent);
    bad = s;
    bad.in_sync_bcl = 999;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEnoent);
    bad = s;
    bad.in_sync_rcl = r.syncobj();   // a syncobj with no fence
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);
    bad = render_only;
    bad.in_sync_bcl = 999;           // no bin job: its in-sync is not looked at
    CHECK(r.call(kIoctlSubmitCl, bad) == 0);
    bad = s;
    bad.bo_handle_count = 0;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);
    bad = s;
    bad.bo_handles = UserMemory::kFaulting;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEfault);
    bad = s;
    bad.bo_handles = r.user.put_array(std::vector<uint32_t>{f.cl, 55});
    bad.bo_handle_count = 2;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEnoent);
    bad = s;
    bad.perfmon_id = 12;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEnoent);
    bad = s;
    bad.rcl_end = bad.rcl_start;     // (the device's own check: an empty render list)
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);
    bad = s;
    bad.rcl_start = 0x00F00000;      // not mapped
    bad.rcl_end = 0x00F00100;
    CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);
    CHECK(r.clean());
  }
}

// The buffers' fences: a render job waits for the jobs that used its buffers before (implicit synchronisation), the bin job does not.
void test_implicit_waits() {
  Rig r(71);
  Frame f = make_frame(r);
  r.board.gpu.auto_complete = false;
  SubmitCl s = cl_submit(r, f);
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  r.board.gpu.complete('b');
  r.device.poll();
  CHECK(r.board.gpu.started_count('r') == 1);
  // A TFU job on the render target waits for the render job.
  SubmitTfu t = {};
  t.icfg = 0x100;
  t.bo_handles[0] = f.target;
  CHECK(r.call(kIoctlSubmitTfu, t) == 0);
  r.device.poll();
  CHECK(r.board.gpu.started_count('t') == 0);
  // A second frame on the same buffers: its bin job starts, its render job waits behind the TFU job.
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  r.board.gpu.complete('r');
  r.device.poll();
  CHECK(r.board.gpu.started_count('t') == 1);
  r.board.gpu.complete('b');
  r.device.poll();
  CHECK(r.board.gpu.started_count('b') == 2 && r.board.gpu.started_count('r') == 1);
  r.board.gpu.complete('t');
  r.device.poll();
  CHECK(r.board.gpu.started_count('r') == 2);
  r.board.gpu.complete('r');
  r.device.poll();
  CHECK(r.clean());
}

// --- the multisync extension

void test_multisync() {
  Rig r(71);
  Frame f = make_frame(r);
  const uint32_t a = r.syncobj(), b = r.syncobj(), signaled = r.syncobj(true);
  // A job whose fence the in-syncs will name.
  r.board.gpu.auto_complete = false;
  SubmitTfu t = {};
  t.out_sync = a;
  CHECK(r.call(kIoctlSubmitTfu, t) == 0);
  const Vc6V3dFence tfu = r.state(a).fence;
  CHECK(tfu.queue == Queue::Tfu);

  auto multisync = [&](std::vector<Sem> in, std::vector<Sem> out, uint32_t stage) {
    MultiSync m = {};
    m.base.id = kExtMultiSync;
    m.in_syncs = r.user.put_array(in);
    m.in_sync_count = uint32_t(in.size());
    m.out_syncs = r.user.put_array(out);
    m.out_sync_count = uint32_t(out.size());
    m.wait_stage = stage;
    return m;
  };
  // in-syncs at the RENDER stage: the bin job runs, the render job waits for the TFU job; both out-syncs take the render fence, and the plain
  // out_sync is ignored.
  MultiSync m = multisync({Sem{a, 0, 0, {}}, Sem{signaled, 0, 0, {}}}, {Sem{b, 0, 0, {}}, Sem{a, 0, 0, {}}}, uint32_t(Queue::Render));
  SubmitCl s = cl_submit(r, f);
  s.flags = kSubmitExtension;
  s.extensions = r.user.put(m);
  s.out_sync = 999;   // ignored with multisync
  s.in_sync_rcl = 999;
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  r.device.poll();
  CHECK(r.board.gpu.started_count('b') == 1 && r.board.gpu.started_count('r') == 0);
  CHECK(r.state(b).fence.queue == Queue::Render && r.state(a).fence.queue == Queue::Render);
  r.board.gpu.complete('b');
  r.board.gpu.complete('t');
  r.device.poll();
  CHECK(r.board.gpu.started_count('r') == 1);
  r.board.gpu.complete('r');
  r.device.poll();

  // At the BIN stage the bin job waits.
  const uint32_t c = r.syncobj();
  t.out_sync = c;
  CHECK(r.call(kIoctlSubmitTfu, t) == 0);
  m = multisync({Sem{c, 0, 0, {}}}, {}, uint32_t(Queue::Bin));
  s.extensions = r.user.put(m);
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  r.device.poll();
  CHECK(r.board.gpu.started_count('b') == 1);
  r.board.gpu.complete('t');
  r.device.poll();
  CHECK(r.board.gpu.started_count('b') == 2);
  r.board.gpu.complete('b');
  r.device.poll();
  r.board.gpu.complete('r');
  r.device.poll();

  // Refusals.
  SubmitCl bad = s;
  MultiSync two = multisync({}, {Sem{b, 0, 0, {}}}, 0);
  two.base.next = r.user.put(two);
  bad.extensions = r.user.put(two);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);   // two multisync extensions
  MultiSync none = multisync({}, {}, 0);
  bad.extensions = r.user.put(none);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);   // no syncs
  MultiSync padded = multisync({}, {Sem{b, 0, 0, {}}}, 0);
  padded.pad = 1;
  bad.extensions = r.user.put(padded);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);
  MultiSync unknown_out = multisync({}, {Sem{999, 0, 0, {}}}, 0);
  bad.extensions = r.user.put(unknown_out);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);   // an unknown out-sync
  MultiSync unknown_in = multisync({Sem{999, 0, 0, {}}}, {}, uint32_t(Queue::Render));
  bad.extensions = r.user.put(unknown_in);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEnoent);   // an unknown in-sync
  MultiSync faulting = multisync({}, {}, uint32_t(Queue::Render));
  faulting.in_syncs = UserMemory::kFaulting;
  faulting.in_sync_count = 1;
  bad.extensions = r.user.put(faulting);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEfault);
  bad.extensions = UserMemory::kFaulting;
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEfault);
  Extension odd = {0, 99, 0};
  bad.extensions = r.user.put(odd);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);   // an unknown id
  TimestampQuery cpu_ext = {};
  cpu_ext.base.id = kExtCpuTimestampQuery;
  bad.extensions = r.user.put(cpu_ext);
  CHECK(r.call(kIoctlSubmitCl, bad) == -kEinval);   // a CPU-job extension on a GPU submission
  r.board.gpu.auto_complete = true;
  CHECK(r.clean());
}

// --- SUBMIT_TFU, SUBMIT_CSD

void test_submit_tfu_csd() {
  Rig r(71);
  const uint32_t dst = r.create(4096), src = r.create(4096);
  const uint32_t out = r.syncobj();
  SubmitTfu t = {};
  t.icfg = 0x1234;
  t.iia = r.offset_of(src);
  t.ioa = r.offset_of(dst);
  t.v71.ioc = 0x77;
  t.bo_handles[0] = dst;
  t.bo_handles[1] = src;
  t.bo_handles[3] = 999;   // after the first 0: not looked at
  t.out_sync = out;
  CHECK(r.call(kIoctlSubmitTfu, t) == 0);
  CHECK(r.board.gpu.started_count('t') == 1);
  CHECK(r.state(out).fence.queue == Queue::Tfu);
  Vc6V3dFence fences[kQueueCount];
  r.file->lookup(src)->fences(fences);
  CHECK(fences[uint32_t(Queue::Tfu)].value == r.state(out).fence.value);
  SubmitTfu bad = t;
  bad.bo_handles[1] = 999;
  CHECK(r.call(kIoctlSubmitTfu, bad) == -kEnoent);
  bad = t;
  bad.flags = 1;   // a flag without EXTENSION
  CHECK(r.call(kIoctlSubmitTfu, bad) == -kEinval);
  bad = t;
  bad.out_sync = 999;
  CHECK(r.call(kIoctlSubmitTfu, bad) == -kEnoent);
  bad = t;
  bad.in_sync = 999;
  CHECK(r.call(kIoctlSubmitTfu, bad) == -kEnoent);

  SubmitCsd c = {};
  c.cfg[0] = 1u << 16;
  c.cfg[1] = 1u << 16;
  c.cfg[2] = 1u << 16;
  c.cfg[3] = 64;
  c.cfg[5] = r.offset_of(src);
  const uint64_t handles = r.user.put_array(std::vector<uint32_t>{dst});
  c.bo_handles = handles;
  c.bo_handle_count = 1;
  c.out_sync = out;
  CHECK(r.call(kIoctlSubmitCsd, c) == 0);
  CHECK(r.state(out).fence.queue == Queue::CacheClean);   // a cache clean always follows
  CHECK(r.file->syncobj_wait(out, 1'000'000'000) == 0);
  CHECK(r.board.gpu.started_count('c') == 1);
  SubmitCsd cbad = c;
  cbad.pad = 1;
  CHECK(r.call(kIoctlSubmitCsd, cbad) == -kEinval);
  cbad = c;
  cbad.bo_handle_count = 0;
  CHECK(r.call(kIoctlSubmitCsd, cbad) == -kEinval);
  cbad = c;
  cbad.flags = 1;
  CHECK(r.call(kIoctlSubmitCsd, cbad) == -kEinval);
  cbad = c;
  cbad.perfmon_id = 3;
  CHECK(r.call(kIoctlSubmitCsd, cbad) == -kEnoent);
  // No CSD below 4.1.
  Rig old(33);
  SubmitCsd o = {};
  CHECK(old.call(kIoctlSubmitCsd, o) == -kEinval);
  CHECK(r.clean());
}

// --- SUBMIT_CPU

SubmitCpu cpu_submit(Rig& r, uint64_t extension, std::vector<uint32_t> handles) {
  SubmitCpu s = {};
  s.flags = kSubmitExtension;
  s.extensions = extension;
  s.bo_handles = r.user.put_array(handles);
  s.bo_handle_count = uint32_t(handles.size());
  return s;
}

void test_timestamps() {
  Rig r(71);
  const uint32_t queries = r.create(4096), results = r.create(4096);
  ByteView qv = r.view(queries), rv = r.view(results);
  put64(qv, 16, 0xDEAD);
  r.board.time.delay_us(1234);
  // Timestamp query: the time at the first query, 0 at the others, the syncobjs take the job's fence.
  const uint32_t s0 = r.syncobj(), s1 = r.syncobj();
  TimestampQuery tq = {};
  tq.base.id = kExtCpuTimestampQuery;
  tq.offsets = r.user.put_array(std::vector<uint32_t>{8, 16});
  tq.syncs = r.user.put_array(std::vector<uint32_t>{s0, s1});
  tq.count = 2;
  SubmitCpu s = cpu_submit(r, r.user.put(tq), {queries});
  CHECK(r.call(kIoctlSubmitCpu, s) == 0);
  CHECK(r.state(s0).fence.queue == Queue::Cpu && r.state(s1).fence.value == r.state(s0).fence.value);
  CHECK(r.file->syncobj_wait(s0, 1'000'000'000) == 0);
  CHECK(get64(qv, 8) >= 1234'000 && get64(qv, 16) == 0);

  // Copy: query 0 available (its syncobj has the finished fence), query 1 from a signalled syncobj, query 2 from an empty one.
  const uint32_t signaled = r.syncobj(true), empty = r.syncobj();
  put64(qv, 24, 0x55);
  put64(qv, 32, 0x66);
  CopyTimestampQuery cq = {};
  cq.base.id = kExtCpuCopyTimestampQuery;
  cq.do_64bit = 1;
  cq.availability_bit = 1;
  cq.offset = 0;
  cq.stride = 16;
  cq.count = 3;
  cq.offsets = r.user.put_array(std::vector<uint32_t>{8, 24, 32});
  cq.syncs = r.user.put_array(std::vector<uint32_t>{s0, signaled, empty});
  s = cpu_submit(r, r.user.put(cq), {results, queries});
  CHECK(r.call(kIoctlSubmitCpu, s) == 0);
  WaitBo w = {results, 0, 1'000'000'000};
  CHECK(r.call(kIoctlWaitBo, w) == 0);
  CHECK(get64(rv, 0) == get64(qv, 8) && get64(rv, 8) == 1);
  CHECK(get64(rv, 16) == 0x55 && get64(rv, 24) == 1);
  CHECK(get64(rv, 32) == 0 && get64(rv, 40) == 0);   // not available, not partial: value left, availability 0

  // Reset: the values zeroed and the syncobjs emptied.
  ResetTimestampQuery rq = {};
  rq.base.id = kExtCpuResetTimestampQuery;
  rq.syncs = r.user.put_array(std::vector<uint32_t>{s0, s1});
  rq.offset = 8;
  rq.count = 2;
  s = cpu_submit(r, r.user.put(rq), {queries});
  CHECK(r.call(kIoctlSubmitCpu, s) == 0);
  CHECK(r.state(s0).kind == Vc6V3dSyncState::Kind::Empty && r.state(s1).kind == Vc6V3dSyncState::Kind::Empty);
  w = {queries, 0, 1'000'000'000};
  CHECK(r.call(kIoctlWaitBo, w) == 0);
  CHECK(get64(qv, 8) == 0 && get64(qv, 16) == 0 && get64(qv, 24) == 0x55);

  // 40 queries: more than one device job takes; the first query has the time, the 39 others 0, each syncobj the fence of the job that wrote it.
  std::vector<uint32_t> offsets, syncs;
  for (uint32_t i = 0; i < 40; ++i) {
    offsets.push_back(1024 + 8 * i);
    syncs.push_back(r.syncobj());
    put64(qv, 1024 + 8 * i, 0xFFFF);
  }
  tq.offsets = r.user.put_array(offsets);
  tq.syncs = r.user.put_array(syncs);
  tq.count = 40;
  s = cpu_submit(r, r.user.put(tq), {queries});
  CHECK(r.call(kIoctlSubmitCpu, s) == 0);
  w = {queries, 0, 1'000'000'000};
  CHECK(r.call(kIoctlWaitBo, w) == 0);
  CHECK(get64(qv, 1024) != 0);
  bool zeros = true;
  for (uint32_t i = 1; i < 40; ++i) zeros &= get64(qv, 1024 + 8 * i) == 0;
  CHECK(zeros);
  CHECK(r.state(syncs[0]).fence.value + 1 == r.state(syncs[39]).fence.value);
  CHECK(r.state(syncs[31]).fence.value == r.state(syncs[0]).fence.value);
  // ... and a copy of all 40 (two device jobs, the second starting 32 strides on).
  cq.count = 40;
  cq.do_64bit = 0;
  cq.availability_bit = 0;
  cq.stride = 4;
  cq.offset = 0;
  cq.offsets = tq.offsets;
  cq.syncs = tq.syncs;
  put32(rv, 4 * 39, 0xABCD);
  s = cpu_submit(r, r.user.put(cq), {results, queries});
  CHECK(r.call(kIoctlSubmitCpu, s) == 0);
  w = {results, 0, 1'000'000'000};
  CHECK(r.call(kIoctlWaitBo, w) == 0);
  CHECK(get32(rv, 0) == uint32_t(get64(qv, 1024)) && get32(rv, 4 * 39) == 0);
  // A timestamp query with no queries only carries a fence.
  tq.count = 0;
  s = cpu_submit(r, r.user.put(tq), {queries});
  CHECK(r.call(kIoctlSubmitCpu, s) == 0);

  // Refusals.
  SubmitCpu bad = {};
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);   // no CPU-job extension
  bad = cpu_submit(r, r.user.put(tq), {queries, results});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);   // two buffers for a timestamp query
  bad = cpu_submit(r, r.user.put(cq), {results});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);   // one for a copy
  bad = cpu_submit(r, r.user.put(tq), {queries});
  bad.flags = 4;
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);
  TimestampQuery twice = tq;
  twice.base.next = r.user.put(tq);
  bad = cpu_submit(r, r.user.put(twice), {queries});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);   // two CPU-job extensions
  TimestampQuery padded = tq;
  padded.pad = 1;
  bad = cpu_submit(r, r.user.put(padded), {queries});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);
  TimestampQuery unknown_sync = tq;
  unknown_sync.count = 1;
  unknown_sync.syncs = r.user.put_array(std::vector<uint32_t>{999});
  bad = cpu_submit(r, r.user.put(unknown_sync), {queries});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEnoent);
  TimestampQuery faulting = tq;
  faulting.count = 1;
  faulting.offsets = UserMemory::kFaulting;
  bad = cpu_submit(r, r.user.put(faulting), {queries});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEfault);
  TimestampQuery outside = tq;
  outside.count = 1;
  outside.offsets = r.user.put_array(std::vector<uint32_t>{4096 - 4});
  outside.syncs = r.user.put_array(std::vector<uint32_t>{s0});
  bad = cpu_submit(r, r.user.put(outside), {queries});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);   // past the buffer
  CopyTimestampQuery long_copy = cq;
  long_copy.count = 2;
  long_copy.stride = 4093;   // 4093 + 4 bytes: one past the end
  bad = cpu_submit(r, r.user.put(long_copy), {results, queries});
  CHECK(r.call(kIoctlSubmitCpu, bad) == -kEinval);   // the destination extent leaves the buffer
  CHECK(r.clean());
}

void test_indirect_csd() {
  Rig r(71, true);
  const uint32_t counts = r.create(4096), uniforms = r.create(4096), data = r.create(4096);
  put32(r.view(counts), 16, 3);
  put32(r.view(counts), 20, 2);
  put32(r.view(counts), 24, 1);
  IndirectCsd ic = {};
  ic.base.id = kExtCpuIndirectCsd;
  ic.submit.cfg[3] = 64;
  ic.submit.cfg[5] = r.offset_of(data);
  ic.submit.bo_handles = r.user.put_array(std::vector<uint32_t>{data});
  ic.submit.bo_handle_count = 1;
  ic.indirect = uniforms;
  ic.offset = 16;
  ic.wg_size = 64;
  ic.wg_uniform_offsets[0] = 2;
  ic.wg_uniform_offsets[1] = kNoUniformOffset;
  ic.wg_uniform_offsets[2] = 4;
  const uint32_t out = r.syncobj();
  MultiSync m = {};
  m.base.id = kExtMultiSync;
  m.out_syncs = r.user.put_array(std::vector<Sem>{Sem{out, 0, 0, {}}});
  m.out_sync_count = 1;
  ic.base.next = r.user.put(m);
  SubmitCpu s = cpu_submit(r, r.user.put(ic), {counts});
  CHECK(r.call(kIoctlSubmitCpu, s) == 0);
  CHECK(r.state(out).fence.queue == Queue::CacheClean);
  CHECK(r.file->syncobj_wait(out, 1'000'000'000) == 0);
  CHECK(r.board.gpu.started_count('c') == 1);
  CHECK(get32(r.view(uniforms), 8) == 3 && get32(r.view(uniforms), 16) == 1 && get32(r.view(uniforms), 12) == 0);
  // The CSD job's buffer took the submission's fence; the uniform buffer (not in any job's list) did not.
  Vc6V3dFence fences[kQueueCount];
  r.file->lookup(data)->fences(fences);
  CHECK(fences[uint32_t(Queue::CacheClean)].value == r.state(out).fence.value);
  r.file->lookup(uniforms)->fences(fences);
  CHECK(!fences[uint32_t(Queue::CacheClean)].valid());

  IndirectCsd bad = ic;
  bad.base.next = 0;
  bad.indirect = 999;
  s = cpu_submit(r, r.user.put(bad), {counts});
  CHECK(r.call(kIoctlSubmitCpu, s) == -kEnoent);
  bad = ic;
  bad.base.next = 0;
  bad.submit.bo_handle_count = 0;
  s = cpu_submit(r, r.user.put(bad), {counts});
  CHECK(r.call(kIoctlSubmitCpu, s) == -kEinval);
  bad = ic;
  bad.base.next = 0;
  bad.offset = 4096 - 8;
  s = cpu_submit(r, r.user.put(bad), {counts});
  CHECK(r.call(kIoctlSubmitCpu, s) == -kEinval);
  bad = ic;
  bad.base.next = 0;
  bad.wg_uniform_offsets[0] = 1024;   // word 1024: past the 4 KiB uniform buffer
  s = cpu_submit(r, r.user.put(bad), {counts});
  CHECK(r.call(kIoctlSubmitCpu, s) == -kEinval);
  bad = ic;
  bad.base.next = 0;
  s = cpu_submit(r, r.user.put(bad), {});
  CHECK(r.call(kIoctlSubmitCpu, s) == -kEinval);   // one buffer needed
  CHECK(r.clean());
}

// --- performance monitors

void test_perfmons() {
  Rig r(71);
  PerfmonCreate c = {};
  c.ncounters = 2;
  c.counters[0] = 1;
  c.counters[1] = 92;
  CHECK(r.call(kIoctlPerfmonCreate, c) == 0 && c.id != 0);
  const uint32_t mine = c.id;
  PerfmonCreate bad = c;
  bad.ncounters = 0;
  CHECK(r.call(kIoctlPerfmonCreate, bad) == -kEinval);
  bad.ncounters = 33;
  CHECK(r.call(kIoctlPerfmonCreate, bad) == -kEinval);
  bad = c;
  bad.counters[1] = 93;   // past the 93 sources of 7.1
  CHECK(r.call(kIoctlPerfmonCreate, bad) == -kEinval);
  PerfmonCreate theirs = c;
  CHECK(r.call(kIoctlPerfmonCreate, theirs, r.other.get()) == 0);

  // Values: the monitor's own number of u64 go to the user array.
  PerfmonGetValues g = {mine, 0, r.user.put_array(std::vector<uint64_t>{7, 7, 7})};
  CHECK(r.call(kIoctlPerfmonGetValues, g) == 0);
  CHECK(r.user.get<uint64_t>(g.values_ptr) == 0 && r.user.get<uint64_t>(g.values_ptr + 8) == 0 && r.user.get<uint64_t>(g.values_ptr + 16) == 7);
  PerfmonGetValues gbad = g;
  gbad.pad = 1;
  CHECK(r.call(kIoctlPerfmonGetValues, gbad) == -kEinval);
  gbad = g;
  gbad.id = theirs.id;   // another file's monitor is unknown here
  CHECK(r.call(kIoctlPerfmonGetValues, gbad) == -kEinval);
  gbad = g;
  gbad.values_ptr = UserMemory::kFaulting;
  CHECK(r.call(kIoctlPerfmonGetValues, gbad) == -kEfault);

  Frame f = make_frame(r);
  SubmitCl s = cl_submit(r, f);

  // Counter descriptions.
  PerfmonGetCounter d = {};
  d.counter = 0;
  CHECK(r.call(kIoctlPerfmonGetCounter, d) == 0);
  CHECK(d.name[0] != 0 && d.category[0] != 0 && d.description[0] == 0);
  CHECK(strlen(d.name) < sizeof(d.name) && strlen(d.category) < sizeof(d.category));
  d.counter = 93;
  CHECK(r.call(kIoctlPerfmonGetCounter, d) == -kEinval);
  d.counter = 0;
  d.reserved[3] = 1;
  CHECK(r.call(kIoctlPerfmonGetCounter, d) == -kEinval);
  Rig old(33);
  PerfmonGetCounter od = {};
  CHECK(old.call(kIoctlPerfmonGetCounter, od) == -kEopnotsupp);

  // The global monitor: own jobs refused (-EAGAIN) while it is set; -EBUSY for a second; CLEAR with none set is -EINVAL.
  PerfmonSetGlobal sg = {0, mine};
  CHECK(r.call(kIoctlPerfmonSetGlobal, sg) == 0);
  CHECK(r.device.global_perfmon() == mine);
  s.perfmon_id = mine;
  CHECK(r.call(kIoctlSubmitCl, s) == -kEagain);
  s.perfmon_id = 12345;   // the global check comes before the lookup
  CHECK(r.call(kIoctlSubmitCl, s) == -kEagain);
  PerfmonSetGlobal busy = {0, theirs.id};
  CHECK(r.call(kIoctlPerfmonSetGlobal, busy, r.other.get()) == -kEbusy);
  PerfmonSetGlobal foreign = {0, theirs.id};
  CHECK(r.call(kIoctlPerfmonSetGlobal, foreign) == -kEinval);
  PerfmonSetGlobal flags = {2, mine};
  CHECK(r.call(kIoctlPerfmonSetGlobal, flags) == -kEinval);
  PerfmonSetGlobal clear = {kPerfmonClearGlobal, mine};
  CHECK(r.call(kIoctlPerfmonSetGlobal, clear) == 0);
  CHECK(r.device.global_perfmon() == 0);
  CHECK(r.call(kIoctlPerfmonSetGlobal, clear) == -kEinval);
  // A job with its own monitor (captured and stopped when the job ends, so a global monitor may be set again); another file's id is -ENOENT.
  s.perfmon_id = mine;
  r.board.gpu.job_counts[0] = 5;   // what each job adds to counters 0 and 1
  r.board.gpu.job_counts[1] = 7;
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  WaitBo idle = {f.target, 0, 1'000'000'000};
  CHECK(r.call(kIoctlWaitBo, idle) == 0);
  CHECK(r.call(kIoctlPerfmonSetGlobal, sg) == 0);
  CHECK(r.call(kIoctlPerfmonSetGlobal, clear) == 0);
  s.perfmon_id = theirs.id;
  CHECK(r.call(kIoctlSubmitCl, s) == -kEnoent);

  // Performance queries: a reset and a copy of two queries, the second naming another file's monitor (skipped: zeros).
  const uint32_t q0 = r.syncobj(true), q1 = r.syncobj();
  const uint32_t results = r.create(4096);
  CopyPerformanceQuery cp = {};
  cp.base.id = kExtCpuCopyPerformanceQuery;
  cp.do_64bit = 1;
  cp.do_partial = 1;
  cp.availability_bit = 1;
  cp.stride = 512;
  cp.nperfmons = 1;
  cp.ncounters = 2;
  cp.count = 2;
  cp.syncs = r.user.put_array(std::vector<uint32_t>{q0, q1});
  const uint64_t ids0 = r.user.put_array(std::vector<uint32_t>{mine});
  const uint64_t ids1 = r.user.put_array(std::vector<uint32_t>{theirs.id});
  cp.kperfmon_ids = r.user.put_array(std::vector<uint64_t>{ids0, ids1});
  put64(r.view(results), 512, 0x99);
  SubmitCpu sc = cpu_submit(r, r.user.put(cp), {results});
  CHECK(r.call(kIoctlSubmitCpu, sc) == 0);
  WaitBo w = {results, 0, 1'000'000'000};
  CHECK(r.call(kIoctlWaitBo, w) == 0);
  // Query 0: the monitor's two counters (a bin and a render job counted), then the availability at element ncounters.
  CHECK(get64(r.view(results), 0) == 10 && get64(r.view(results), 8) == 14);
  CHECK(get64(r.view(results), 16) == 1);                                      // query 0 available (signalled syncobj)
  CHECK(get64(r.view(results), 512) == 0 && get64(r.view(results), 528) == 0);   // query 1: partial zeros, not available
  ResetPerformanceQuery rp = {};
  rp.base.id = kExtCpuResetPerformanceQuery;
  rp.syncs = cp.syncs;
  rp.count = 2;
  rp.nperfmons = 1;
  rp.kperfmon_ids = cp.kperfmon_ids;
  sc = cpu_submit(r, r.user.put(rp), {});
  CHECK(r.call(kIoctlSubmitCpu, sc) == 0);
  CHECK(r.state(q0).kind == Vc6V3dSyncState::Kind::Empty);
  ResetPerformanceQuery too_many = rp;
  too_many.nperfmons = kMaxQueryPerfmons + 1;
  sc = cpu_submit(r, r.user.put(too_many), {});
  CHECK(r.call(kIoctlSubmitCpu, sc) == -kEinval);
  CopyPerformanceQuery cpad = cp;
  cpad.pad = 1;
  sc = cpu_submit(r, r.user.put(cpad), {results});
  CHECK(r.call(kIoctlSubmitCpu, sc) == -kEinval);
  CopyPerformanceQuery cwide = cp;
  cwide.stride = 4096;   // query 1 would write past the buffer (32 counters of 8 bytes per monitor)
  sc = cpu_submit(r, r.user.put(cwide), {results});
  CHECK(r.call(kIoctlSubmitCpu, sc) == -kEinval);

  // Destroy: another file's id is -EINVAL; a file's monitors go with it, a global one is cleared.
  PerfmonDestroy pd = {theirs.id};
  CHECK(r.call(kIoctlPerfmonDestroy, pd) == -kEinval);
  CHECK(r.call(kIoctlPerfmonSetGlobal, busy, r.other.get()) == 0);
  r.other.reset();
  CHECK(r.device.global_perfmon() == 0);
  pd.id = mine;
  CHECK(r.call(kIoctlPerfmonDestroy, pd) == 0);
  CHECK(r.call(kIoctlPerfmonDestroy, pd) == -kEinval);
  CHECK(r.clean());
}

// --- syncobjs

void test_syncobjs() {
  Rig r(42);
  uint32_t h = 0;
  CHECK(r.file->syncobj_create(2, &h) == -kEinval);
  const uint32_t a = r.syncobj(), b = r.syncobj(true);
  CHECK(a == 1 && b == 2);
  CHECK(r.state(b).kind == Vc6V3dSyncState::Kind::Signaled);
  CHECK(r.file->syncobj_wait(b, 0) == 0);
  CHECK(r.file->syncobj_wait(a, 0) == -kEinval);   // nothing submitted yet
  CHECK(r.file->syncobj_signal(a) == 0 && r.state(a).kind == Vc6V3dSyncState::Kind::Signaled);
  CHECK(r.file->syncobj_reset(a) == 0 && r.state(a).kind == Vc6V3dSyncState::Kind::Empty);
  CHECK(r.file->syncobj_destroy(a) == 0);
  CHECK(r.file->syncobj_destroy(a) == -kEinval && r.file->syncobj_reset(a) == -kEinval && r.file->syncobj_signal(a) == -kEinval);
  CHECK(r.syncobj() == 1);   // the lowest free handle again
  Vc6V3dSyncState never{Vc6V3dSyncState::Kind::Fence, Vc6V3dFence{Queue::Render, 50}};
  CHECK(r.file->syncobj_replace(b, never) == -kEinval);   // a fence not handed out
  CHECK(r.file->syncobj_replace(99, Vc6V3dSyncState{}) == -kEinval);
  // A sync file moved between files: the fence of one file's job waited for by another's.
  r.board.gpu.auto_complete = false;
  const uint32_t out = r.syncobj();
  SubmitTfu t = {};
  t.out_sync = out;
  CHECK(r.call(kIoctlSubmitTfu, t) == 0);
  const uint32_t theirs = r.syncobj(false, r.other.get());
  CHECK(r.other->syncobj_replace(theirs, r.state(out)) == 0);
  CHECK(r.other->syncobj_wait(theirs, 1000) == -kEtime);
  r.board.gpu.complete('t');
  r.device.poll();
  CHECK(r.other->syncobj_wait(theirs, 1000) == 0);
}

// --- resets and full queues

void test_resets() {
  Rig r(71);
  Frame f = make_frame(r);
  r.board.gpu.hang_render = true;
  SubmitCl s = cl_submit(r, f, false);
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  WaitBo w = {f.target, 0, 10'000'000'000ull};
  CHECK(r.call(kIoctlWaitBo, w) == 0);   // a failed job's buffer is idle too
  r.board.gpu.hang_render = false;
  GetParam g = {kParamGlobalResetCounter, 0, 0};
  CHECK(r.call(kIoctlGetParam, g) == 0 && g.value == 1);
  g = {kParamContextResetCounter, 0, 0};
  CHECK(r.call(kIoctlGetParam, g) == 0 && g.value == 1);
  CHECK(r.call(kIoctlGetParam, g, r.other.get()) == 0 && g.value == 0);
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  CHECK(r.call(kIoctlWaitBo, w) == 0);
  g = {kParamContextResetCounter, 0, 0};
  CHECK(r.call(kIoctlGetParam, g) == 0 && g.value == 1);
}

void test_full_queue() {
  // More TFU jobs than the queue holds while the TFU hangs: the submission that finds the queue full waits until the hang check has freed a
  // place, instead of failing.
  Rig r(71);
  const uint32_t dst = r.create(4096);
  r.board.gpu.hang_tfu = true;
  SubmitTfu t = {};
  t.bo_handles[0] = dst;
  int32_t worst = 0;
  for (uint32_t i = 0; i < kQueueDepth + 2; ++i) {
    const int32_t result = r.call(kIoctlSubmitTfu, t);
    worst = result != 0 ? result : worst;
  }
  CHECK(worst == 0);
  CHECK(r.device.statistics().queues[uint32_t(Queue::Tfu)].hangs >= 1);
  r.board.gpu.hang_tfu = false;
  // Closing the file waits for its jobs before the buffer goes.
  r.file.reset();
  CHECK(r.device.finished(Vc6V3dFence{Queue::Tfu, r.device.last_fence(Queue::Tfu)}));
}

void test_close_while_running() {
  Rig r(42);
  Frame f = make_frame(r);
  r.board.gpu.auto_complete = false;
  SubmitCl s = cl_submit(r, f);
  CHECK(r.call(kIoctlSubmitCl, s) == 0);
  const uint32_t render = r.offset_of(f.target);
  // The file goes while the jobs run; the buffers stay mapped until the jobs are done (the hang check ends them here).
  r.file.reset();
  CHECK(!r.device.range_mapped(render, 4096, false));
  CHECK(r.device.finished(Vc6V3dFence{Queue::Render, r.device.last_fence(Queue::Render)}));
}

// --- untrusted arguments: every single-bit flip and every truncation of a valid argument (and of the extension it points to)

// Calls `nr` with `valid`, then with each bit of it flipped and with each shorter length; every call must return 0 or a negative errno, and
// the device must still take the valid argument afterwards.
template <class T>
void flip_and_truncate(Rig& r, uint32_t nr, const T& valid, uint32_t* calls) {
  constexpr uint32_t kBytes = sizeof(T);
  uint8_t bytes[kBytes];
  for (uint32_t bit = 0; bit < kBytes * 8; ++bit) {
    memcpy(bytes, &valid, kBytes);
    bytes[bit / 8] ^= uint8_t(1u << (bit % 8));
    const int32_t result = r.file->ioctl(nr, ByteView(bytes, kBytes), r.user);
    CHECK(result <= 0);
    ++*calls;
  }
  for (uint32_t length = 0; length < kBytes; ++length) {
    memcpy(bytes, &valid, kBytes);
    const int32_t result = r.file->ioctl(nr, ByteView(bytes, length), r.user);
    CHECK(result <= 0);
    ++*calls;
  }
  T again = valid;
  CHECK(r.call(nr, again) == 0);
}

void test_bit_flips() {
  for (const uint32_t v : {42u, 71u}) {
    Rig r(v);
    uint32_t calls = 0;
    Frame f = make_frame(r);
    const uint32_t sync = r.syncobj(true);

    GetParam g = {kParamSupportsTfu, 0, 0};
    flip_and_truncate(r, kIoctlGetParam, g, &calls);
    CreateBo c = {4096, 0, 0, 0};
    flip_and_truncate(r, kIoctlCreateBo, c, &calls);
    GetBoOffset o = {f.target, 0};
    flip_and_truncate(r, kIoctlGetBoOffset, o, &calls);
    MmapBo m = {f.target, 0, 0};
    flip_and_truncate(r, kIoctlMmapBo, m, &calls);
    WaitBo w = {f.target, 0, 1'000'000};
    flip_and_truncate(r, kIoctlWaitBo, w, &calls);

    SubmitCl s = cl_submit(r, f);
    s.in_sync_rcl = sync;
    flip_and_truncate(r, kIoctlSubmitCl, s, &calls);

    // A multisync extension in user memory: flips of its own bytes.
    MultiSync ms = {};
    ms.base.id = kExtMultiSync;
    ms.in_syncs = r.user.put_array(std::vector<Sem>{Sem{sync, 0, 0, {}}});
    ms.in_sync_count = 1;
    ms.out_syncs = r.user.put_array(std::vector<Sem>{Sem{sync, 0, 0, {}}});
    ms.out_sync_count = 1;
    ms.wait_stage = uint32_t(Queue::Render);
    for (uint32_t bit = 0; bit <= sizeof(MultiSync) * 8; ++bit) {
      MultiSync flipped = ms;
      uint8_t* raw = reinterpret_cast<uint8_t*>(&flipped);   // test-only: a byte view of a trivially copyable structure
      if (bit < sizeof(MultiSync) * 8) raw[bit / 8] ^= uint8_t(1u << (bit % 8));
      SubmitCl e = cl_submit(r, f);
      e.flags = kSubmitExtension;
      e.extensions = r.user.put(flipped);
      const int32_t result = r.call(kIoctlSubmitCl, e);
      CHECK(result <= 0);
      if (bit == sizeof(MultiSync) * 8) CHECK(result == 0);   // the unflipped extension
      ++calls;
    }

    SubmitTfu t = {};
    t.iia = r.offset_of(f.cl);
    t.ioa = r.offset_of(f.target);
    t.bo_handles[0] = f.target;
    t.bo_handles[1] = f.cl;
    t.in_sync = sync;
    flip_and_truncate(r, kIoctlSubmitTfu, t, &calls);

    SubmitCsd d = {};
    d.cfg[0] = 1u << 16;
    d.cfg[1] = 1u << 16;
    d.cfg[2] = 1u << 16;
    d.cfg[3] = 64;
    d.cfg[5] = r.offset_of(f.cl);
    d.bo_handles = r.user.put_array(std::vector<uint32_t>{f.target});
    d.bo_handle_count = 1;
    flip_and_truncate(r, kIoctlSubmitCsd, d, &calls);

    // Everything submitted finishes; no fault left behind.
    WaitBo idle = {f.target, 0, 5'000'000'000ull};
    CHECK(r.call(kIoctlWaitBo, idle) == 0);
    CHECK(calls > 1000);
  }
}

}  // namespace

int main() {
  test_entry();
  test_params();
  test_buffers();
  test_wait_bo();
  test_submit_cl();
  test_implicit_waits();
  test_multisync();
  test_submit_tfu_csd();
  test_timestamps();
  test_indirect_csd();
  test_perfmons();
  test_syncobjs();
  test_resets();
  test_full_queue();
  test_close_while_running();
  test_bit_flips();
  if (g_failed) {
    printf("Vc6V3dUapiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dUapiTest: all passed\n");
  return 0;
}
