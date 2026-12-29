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

// Host test of the i915 interface of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md section 17) on the whole-board model: the
// device facts per group (engines, timestamp frequency, memory, the GETPARAM answers), the GEM configuration (snooping on G4X/ILK only,
// no aperture mappings), the storage backend (blocks across 2 MiB, kept and discarded pages, every refusal, memory running out), GGTT
// bindings written into the GTT the board sees (snooped entries, a cache-level change rewriting them, the user range), the scheduler
// (execbuffer end to end: the batch start the streamer ran, completion and GEM_WAIT, the video ring on G4X/ILK, awaits holding a request
// back, skipped requests, the payload check, ring space), a hang with GET_RESET_STATS afterwards, a wedged device, and several threads
// submitting and waiting at once.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeIntelGen4Board.hpp"
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915Device.hpp"

using namespace hardware::intel_gen4;
using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;
using drivertest::FakeIntelMemSyncFiles;
using drivertest::FakeIntelMemUser;
using drivertest::IntelGen4Board;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t k965G = 0x29A2, kGm45 = 0x2A42, kG45 = 0x2E22, kIlkDesktop = 0x0042, kIlkMobile = 0x0046;
constexpr uint64_t kUserBuf = 0x10000, kUserData = 0x20000, kUserArgs = 0x30000;
constexpr uint32_t kMiBatchBufferEnd = 0x05000000u;

// The board, a running core and the i915 device on it.
struct Machine {
  explicit Machine(uint16_t id, uint64_t system_bytes = 1ull << 30) : board(id), files(board.arena) {
    core = IntelGen4Core::create(board.config());
    CHECK(core && core->start() == MemStatus::Ok);
    config.core = core.get();
    config.allocator = &board.arena;
    config.time = &board.rig.time;
    config.sync_files = &files;
    config.revision = board.revision;
    config.fsb_hz = 800'000'000;
    config.system_memory_bytes = system_bytes;
    config.system_memory_free = system_bytes / 2;
    MemStatus status = MemStatus::Ok;
    device = IntelGen4I915Device::create(config, &status);
    CHECK(device && status == MemStatus::Ok);
    user.map(kUserBuf, 0x4000);
    user.map(kUserData, 0x10000);
    user.map(kUserArgs, 0x1000);
  }
  ~Machine() {
    device.reset();
    if (core) core->stop();
  }
  IntelGen4Board board;
  FakeIntelMemSyncFiles files;
  UniquePointer<IntelGen4Core> core;
  IntelGen4I915Config config;
  UniquePointer<IntelGen4I915Device> device;
  FakeIntelMemUser user;
  IntelMemCaller caller{};
};

// One open file with helpers for the ioctls the tests use.
struct File {
  explicit File(Machine& m) : m(m), file(*m.device) { CHECK(file.open() == 0); }
  uint32_t create(uint64_t size) {
    u::I915GemCreate a{};
    a.size = size;
    CHECK(file.objects().create(&a) == 0);
    return a.handle;
  }
  SharedPointer<IntelMemI915Object> object(uint32_t handle) {
    SharedPointer<IntelMemI915Object> o;
    CHECK(file.objects().lookup(handle, &o) == 0);
    return o;
  }
  // A batch object holding MI_BATCH_BUFFER_END, MI_NOOP.
  uint32_t batch() {
    const uint32_t handle = create(4096);
    const uint32_t words[2] = {kMiBatchBufferEnd, 0};
    CHECK(m.user.poke(kUserData, words, sizeof(words)));
    u::I915GemPwrite w{};
    w.handle = handle;
    w.size = sizeof(words);
    w.data_ptr = kUserData;
    CHECK(file.objects().pwrite(w, m.user) == 0);
    return handle;
  }
  // Execbuffer of `handles` (the batch last) on `engine`; the exec objects at `slot` in user memory.
  int32_t exec(const std::vector<uint32_t>& handles, uint64_t engine, uint64_t slot = 0, uint64_t extra_flags = 0, uint32_t ctx = 0) {
    const uint64_t base = kUserBuf + slot * 0x400;
    for (size_t i = 0; i < handles.size(); ++i) {
      u::I915GemExecObject2 e{};
      e.handle = handles[i];
      CHECK(m.user.put(base + 56 * i, e));
    }
    u::I915GemExecbuffer2 a{};
    a.buffers_ptr = base;
    a.buffer_count = static_cast<uint32_t>(handles.size());
    a.flags = engine | extra_flags;
    a.rsvd1 = ctx;
    return file.execbuffer(&a, m.caller, m.user, false);
  }
  uint64_t offset_of(uint64_t slot, size_t index) {
    return m.user.get<u::I915GemExecObject2>(kUserBuf + slot * 0x400 + 56 * index).offset;
  }
  int32_t wait(uint32_t handle, int64_t timeout_ns) {
    u::I915GemWait w{};
    w.bo_handle = handle;
    w.timeout_ns = timeout_ns;
    return file.objects().wait(&w);
  }
  uint32_t busy(uint32_t handle) {
    u::I915GemBusy b{};
    b.handle = handle;
    CHECK(file.objects().busy(&b) == 0);
    return b.busy;
  }
  Machine& m;
  IntelGen4I915File file;
};

int32_t param(Machine& m, uint32_t which, int32_t* value) {
  return i915_getparam_value(m.device->facts(), m.caller, static_cast<int32_t>(which), value);
}

// ---------------------------------------------------------------- facts and configuration

void test_facts() {
  const DeviceRow& g965 = *find_device(k965G);
  const DeviceRow& gm45 = *find_device(kGm45);
  const DeviceRow& ilk = *find_device(kIlkMobile);
  Gen4I915Inputs in;
  in.system_memory_bytes = 2ull << 30;
  in.system_memory_free = 1ull << 30;
  in.fsb_hz = 1'066'000'000;
  I915DeviceFacts f;
  CHECK(make_gen4_i915_facts(g965, 3, in, &f) == MemStatus::Ok);
  CHECK(f.pci_device_id == k965G && f.pci_revision == 3 && f.engine_count == 1 && f.engines[0].engine_class == I915EngineClass::Render);
  CHECK(!f.engines[0].has_context_image && f.cs_timestamp_hz == 266'500'000 && !f.has_llc && f.has_secure_batches && f.has_gpu_reset);
  CHECK(f.region_count == 1 && f.regions[0].probed_size == (2ull << 30) && f.regions[0].unallocated_size == (1ull << 30));
  CHECK(f.topology.max_slices == 0 && !f.has_overlay);
  // The 965 has no video ring; asking for one is refused.
  in.video_started = true;
  CHECK(make_gen4_i915_facts(g965, 3, in, &f) == MemStatus::BadArgument);
  CHECK(make_gen4_i915_facts(gm45, 7, in, &f) == MemStatus::Ok);
  CHECK(f.engine_count == 2 && f.engines[1].engine_class == I915EngineClass::Video && f.engines[1].instance == 0);
  CHECK(f.cs_timestamp_hz == 976'562);
  CHECK(make_gen4_i915_facts(ilk, 2, in, &f) == MemStatus::Ok && f.cs_timestamp_hz == 1'000'000);
  // Memory sizes.
  Gen4I915Inputs bad = in;
  bad.system_memory_bytes = 0;
  CHECK(make_gen4_i915_facts(gm45, 0, bad, &f) == MemStatus::BadArgument);
  bad = in;
  bad.system_memory_free = bad.system_memory_bytes + 1;
  CHECK(make_gen4_i915_facts(gm45, 0, bad, &f) == MemStatus::BadArgument);
  // Timestamp frequency: the 965 without an FSB frequency reports none; G4X and Ironlake do not need it.
  CHECK(gen4_cs_timestamp_hz(Group::I965G, 0) == 0 && gen4_cs_timestamp_hz(Group::I965GM, 800'000'000) == 200'000'000);
  CHECK(gen4_cs_timestamp_hz(Group::G45, 0) == 976'562 && gen4_cs_timestamp_hz(Group::Ironlake, 0) == 1'000'000);
  // GEM configuration: snooping on G4X/ILK only, no aperture mappings (R6), the swizzle passed through.
  SwizzleModes sw;
  sw.x = Swizzle::Bit9_10;
  const I915GemConfig c965 = gen4_gem_config(Group::I965G, sw);
  const I915GemConfig cg4x = gen4_gem_config(Group::GM45, sw);
  CHECK(!c965.has_snoop && cg4x.has_snoop && gen4_gem_config(Group::Ironlake, sw).has_snoop);
  CHECK(!c965.has_aperture && !cg4x.has_aperture && c965.cpu_pat && !c965.pxp_available && c965.swizzle.x == Swizzle::Bit9_10);
}

void test_getparam() {
  Machine m(kGm45);
  int32_t v = 0;
  CHECK(param(m, u::kI915ParamChipsetId, &v) == 0 && v == kGm45);
  CHECK(param(m, u::kI915ParamHasBsd, &v) == 0 && v == 1);
  CHECK(param(m, u::kI915ParamCsTimestampFrequency, &v) == 0 && v == 976'562);
  CHECK(param(m, u::kI915ParamHasAliasingPpgtt, &v) == 0 && v == 0);
  CHECK(param(m, u::kI915ParamHasLlc, &v) == 0 && v == 0);
  CHECK(param(m, u::kI915ParamEuTotal, &v) == -err::kNoDev);   // no topology on these parts
  Machine g(k965G);
  CHECK(param(g, u::kI915ParamHasBsd, &v) == 0 && v == 0);
  CHECK(param(g, u::kI915ParamCsTimestampFrequency, &v) == 0 && v == 200'000'000);
  // GET_APERTURE: the GGTT, less what the kernel keeps outside the user range.
  File file(m);
  u::I915GemGetAperture ap{};
  CHECK(file.file.objects().get_aperture(&ap) == 0);
  CHECK(ap.aper_size == m.core->ggtt_bytes() && ap.aper_available_size == m.device->user_end() - m.device->user_start());
  CHECK(ap.aper_available_size >= IntelGen4Core::kMinUserBytes && ap.aper_size - ap.aper_available_size >= IntelGen4Core::kKernelReserveBytes);
}

// ---------------------------------------------------------------- the user range

void test_user_range() {
  IntelGen4Board board(kG45);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  uint64_t start = 0, end = 0, mappable = 0;
  CHECK(core->reserve_user_range(&start, &end, &mappable) == MemStatus::NotReady);
  CHECK(core->start() == MemStatus::Ok);
  CHECK(core->reserve_user_range(&start, &end, &mappable) == MemStatus::Ok);
  CHECK(start != 0 && end > start && (start & 4095) == 0 && end <= core->ggtt_bytes());
  // The aperture covers the GGTT from 0: the range's CPU-reachable part ends at the aperture, clipped to the range. Here the largest
  // free run lies above the 128 MiB aperture (the GGTT allocator keeps the mappable part apart), so none of it is mappable.
  const uint64_t aperture = IntelGen4Board::kApertureBytes;
  CHECK(mappable == (aperture <= start ? start : (aperture < end ? aperture : end)) && start >= aperture && mappable == start);
  // The kernel still has its reserve: a 16 MiB buffer fits beside the range, nothing larger than the reserve does.
  uint64_t probe = 0;
  const uint64_t page = 0x5000000;
  uint64_t s2 = 1, e2 = 1, m2 = 1;
  CHECK(core->reserve_user_range(&s2, &e2, &m2) == MemStatus::Busy && s2 == 0 && e2 == 0 && m2 == 0);
  CHECK(core->map(ArrayView<const uint64_t>(&page, 1), false, false, &probe) == MemStatus::Ok && probe != 0);
  CHECK(probe < start || probe >= end);
  CHECK(core->unmap(probe) == MemStatus::Ok);
  // Entries outside the range are refused; inside, they land in the GTT.
  const uint64_t pages[2] = {0x6000000, 0x6001000};
  CHECK(core->bind_user(start - 4096, ArrayView<const uint64_t>(pages, 2), false) == MemStatus::BadArgument);
  CHECK(core->bind_user(end - 4096, ArrayView<const uint64_t>(pages, 2), false) == MemStatus::BadArgument);
  CHECK(core->bind_user(start, ArrayView<const uint64_t>(pages, 0), false) == MemStatus::BadArgument);
  CHECK(core->bind_user(start + 4096, ArrayView<const uint64_t>(pages, 2), true) == MemStatus::Ok);
  CHECK(board.translate(start + 4096) == 0x6000000 && board.translate(start + 8192) == 0x6001000);
  CHECK((board.gtt_entry(start + 4096) & 0x6) == 0x6);   // 9.1: snooped ("system cached") on G4X
  CHECK(core->unbind_user(start + 4096, 8192) == MemStatus::Ok);
  CHECK(board.gtt_entry(start + 4096) == board.gtt_entry(start + 12288));   // back to scratch
  CHECK(core->unbind_user(start + 1, 4096) == MemStatus::BadArgument);
  core->release_user_range();
  CHECK(core->reserve_user_range(&start, &end, &mappable) == MemStatus::Ok);
  core->stop();
  CHECK(core->bind_user(start, ArrayView<const uint64_t>(pages, 1), false) == MemStatus::NotReady);
}

// ---------------------------------------------------------------- storage and bindings

class Mapper final : public IIntelGen4UserMapper {
 public:
  int32_t map_pages(ArrayView<const uint64_t> pages, bool wc, uint64_t* address) override {
    seen.assign(pages.begin(), pages.end());
    last_wc = wc;
    *address = 0x7f0000000000ull;
    return error;
  }
  std::vector<uint64_t> seen;
  bool last_wc = false;
  int32_t error = 0;
};

void test_storage() {
  Machine m(kGm45);
  IntelGen4I915Memory& mem = m.device->memory();
  File file(m);
  // 3 MiB: two blocks (2 MiB + 1 MiB); a write and read across the block boundary.
  const uint32_t h = file.create(3u << 20);
  SharedPointer<IntelMemI915Object> o = file.object(h);
  CHECK(mem.storage_count() == 1 && mem.resident_bytes() == 0);   // pages are taken at first use
  CHECK(m.device->gem().pin_pages(*o) == 0 && mem.resident_bytes() == (3u << 20));
  uint8_t pattern[64];
  for (int i = 0; i < 64; ++i) pattern[i] = static_cast<uint8_t>(i * 7 + 1);
  const uint64_t across = (2u << 20) - 32;
  CHECK(mem.write_object(*o, across, ConstByteView(pattern, 64)) == 0);
  uint8_t back[64] = {};
  CHECK(mem.read_object(*o, across, ByteView(back, 64)) == 0 && memcmp(back, pattern, 64) == 0);
  CHECK(mem.bus_address(*o, 0) != 0 && mem.bus_address(*o, 2u << 20) != 0 && mem.bus_address(*o, 3u << 20) == 0);
  // Out of range: EFAULT, nothing copied.
  CHECK(mem.read_object(*o, (3u << 20) - 8, ByteView(back, 64)) == -err::kFault);
  CHECK(mem.write_object(*o, ~uint64_t{0} - 4, ConstByteView(pattern, 64)) == -err::kFault);
  // Kept pages keep their contents; discarded ones come back zeroed.
  mem.put_pages(*o, false);
  CHECK(mem.get_pages(*o) == 0 && mem.read_object(*o, across, ByteView(back, 64)) == 0 && memcmp(back, pattern, 64) == 0);
  mem.put_pages(*o, true);
  CHECK(mem.resident_bytes() == 0 && mem.read_object(*o, 0, ByteView(back, 8)) == -err::kFault);
  CHECK(mem.get_pages(*o) == 0 && mem.read_object(*o, across, ByteView(back, 64)) == 0 && back[0] == 0 && back[63] == 0);
  m.device->gem().unpin_pages(*o);
  // Refusals: a kind this backend cannot store, sizes.
  IntelMemI915Object foreign(m.device->gem(), m.board.arena);
  foreign.size = 4096;
  foreign.kind = I915ObjectKind::Imported;
  CHECK(mem.init_object(foreign) == -err::kNoDev);
  foreign.kind = I915ObjectKind::Shmem;
  foreign.size = (IntelGen4I915Memory::kMaxObjectPages + 1) * 4096;
  CHECK(mem.init_object(foreign) == -err::kTooBig);
  foreign.size = 100;
  CHECK(mem.init_object(foreign) == -err::kInval);
  // Memory running out part way (the third 2 MiB block and every smaller one after it): ENOMEM, and nothing stays allocated.
  const uint64_t before = mem.resident_bytes(), device_before = m.board.arena.live_device_bytes();
  const uint32_t huge = file.create(8u << 20);
  m.board.arena.fail_after(2, true);
  CHECK(m.device->gem().pin_pages(*file.object(huge)) == -err::kNoMem && mem.resident_bytes() == before);
  m.board.arena.clear_failures();
  CHECK(m.board.arena.live_device_bytes() == device_before);
  CHECK(file.file.objects().close(huge) == 0);
  // No CPU mappings without the integration's mapper (R8); userptr refused; no VMs; no read-only entries.
  uint64_t address = 1;
  CHECK(mem.map_shmem(*o, 0, 4096, true, &address) == -err::kNoDev && address == 0);
  CHECK(mem.user_range_ok(0x10000, 4096) && !mem.user_range_ok(0xffff800000000000ull, 4096) && !mem.user_range_ok(IntelGen4I915Memory::kUserAddressLimit - 4096, 8192) && mem.userptr_probe(0x10000, 4096) == -err::kFault && !mem.has_mmu_notifier());
  CHECK(!mem.can_map_read_only());
  uint64_t token = 1, total = 1;
  CHECK(mem.create_vm(&token, &total) == -err::kNoDev && token == 0 && total == 0);
  u::I915GemVmControl vm{};
  CHECK(file.file.contexts().vm_create(&vm, m.user) != 0);
  // With a mapper: the pages of the range, in order.
  Mapper mapper;
  IntelGen4I915Memory mapped(*m.core, m.board.arena, &mapper);
  IntelMemI915Object own(m.device->gem(), m.board.arena);
  own.size = 3 * 4096;
  CHECK(mapped.init_object(own) == 0 && mapped.get_pages(own) == 0);
  CHECK(mapped.map_shmem(own, 4096, 8000, false, &address) == 0 && address == 0x7f0000000000ull && !mapper.last_wc);
  CHECK(mapper.seen.size() == 2 && mapper.seen[0] == mapped.bus_address(own, 4096) && mapper.seen[1] == mapped.bus_address(own, 8192));
  CHECK(mapped.map_shmem(own, 100, 4096, true, &address) == -err::kInval);
  CHECK(mapped.map_shmem(own, 8192, 8192, true, &address) == -err::kInval);
  mapper.error = -err::kNoMem;
  CHECK(mapped.map_shmem(own, 0, 4096, true, &address) == -err::kNoMem);
  mapped.release_object(own);
  CHECK(mapped.storage_count() == 0);
}

void test_bindings() {
  for (uint16_t id : {k965G, kGm45}) {
    Machine m(id);
    IntelGen4I915Memory& mem = m.device->memory();
    File file(m);
    const uint32_t h = file.create(8192);
    SharedPointer<IntelMemI915Object> o = file.object(h);
    const uint64_t start = m.device->user_start();
    CHECK(mem.bind(0, *o, start, kI915BindGlobal) == -err::kFault);   // no pages yet
    CHECK(m.device->gem().pin_pages(*o) == 0);
    CHECK(mem.bind(1, *o, start, kI915BindGlobal) == -err::kInval);                     // no VM
    CHECK(mem.bind(0, *o, start, kI915BindLocal) == -err::kInval);                      // no PPGTT
    CHECK(mem.bind(0, *o, start - 4096, kI915BindGlobal) == -err::kInval);              // outside the range
    CHECK(mem.bind(0, *o, m.device->user_end() - 4096, kI915BindGlobal) == -err::kInval);
    CHECK(mem.bind(0, *o, start + 0x10000, kI915BindGlobal) == 0 && mem.binding_count() == 1);
    CHECK(m.board.translate(start + 0x10000) == mem.bus_address(*o, 0) && m.board.translate(start + 0x11000) == mem.bus_address(*o, 4096));
    CHECK((m.board.gtt_entry(start + 0x10000) & 0x6) == 0);   // uncached by default
    CHECK(mem.bind(0, *o, start + 0x20000, kI915BindGlobal) == -err::kInval);   // one binding per object
    // SET_CACHING(CACHED): snooped entries on G4X; the 965 refuses it (no snooping, 9.1).
    u::I915GemCaching c{};
    c.handle = h;
    c.caching = 1;
    const int32_t set = file.file.objects().set_caching(c);
    if (id == k965G) {
      CHECK(set != 0 && (m.board.gtt_entry(start + 0x10000) & 0x6) == 0);
    } else {
      CHECK(set == 0 && (m.board.gtt_entry(start + 0x10000) & 0x6) == 0x6 && (m.board.gtt_entry(start + 0x11000) & 0x6) == 0x6);
      c.caching = 0;
      CHECK(file.file.objects().set_caching(c) == 0 && (m.board.gtt_entry(start + 0x10000) & 0x6) == 0);
    }
    CHECK(mem.tiling_changed(*o) == 0 && mem.pin_fence(o->id, FenceRegion{}) == -err::kInval);
    mem.unbind(0, start + 0x10000, 8192, kI915BindGlobal);
    CHECK(mem.binding_count() == 0 && m.board.gtt_entry(start + 0x10000) == m.board.gtt_entry(start + 0x30000));
    m.device->gem().unpin_pages(*o);
  }
}

// ---------------------------------------------------------------- execbuffer end to end

void test_execbuffer(uint16_t id) {
  Machine m(id);
  File file(m);
  const uint32_t data = file.create(8192);
  const uint32_t batch = file.batch();
  CHECK(file.exec({data, batch}, u::kI915ExecRender) == 0);
  // The scheduler put the request on the render ring at once: the streamer ran the 10.4 request with the user's batch address.
  const uint64_t batch_offset = file.offset_of(0, 1);
  CHECK(batch_offset >= m.device->user_start() && batch_offset < m.device->user_end());
  CHECK(m.board.batch_starts.size() == 1 && m.board.batch_starts[0].ring == 0x2000);
  CHECK(m.board.batch_starts[0].address == batch_offset && m.board.batch_starts[0].header == 0x18800180u);
  // The GTT maps the batch address to the object's first page, which holds what was written.
  SharedPointer<IntelMemI915Object> b = file.object(batch);
  CHECK(m.board.translate(batch_offset) == m.device->memory().bus_address(*b, 0));
  CHECK(*reinterpret_cast<const uint32_t*>(hardware::driver::dma_pointer(m.board.translate(batch_offset))) == kMiBatchBufferEnd);
  // Completion: GEM_WAIT returns, the object is idle.
  CHECK(file.wait(data, 1'000'000'000) == 0 && file.busy(data) == 0 && m.device->scheduler().pending(Engine::Render) == 0);
  // A second call with the objects where they were: nothing moves, a second batch start on the ring.
  CHECK(file.exec({data, batch}, u::kI915ExecRender, 1, u::kI915ExecNoReloc) == 0);
  CHECK(m.board.batch_starts.size() == 2 && m.board.batch_starts[1].address == batch_offset);
  CHECK(file.wait(batch, 1'000'000'000) == 0);
  // The video ring on G4X/ILK; the 965 has none (EINVAL from the engine selection).
  const int32_t video = file.exec({batch}, u::kI915ExecBsd, 2);
  if (find_device(id)->group == Group::I965G || find_device(id)->group == Group::I965GM) {
    CHECK(video == -err::kInval && m.board.batch_starts.size() == 2);
  } else {
    CHECK(video == 0 && m.board.batch_starts.size() == 3 && m.board.batch_starts[2].ring == 0x4000);
    CHECK(file.wait(batch, 1'000'000'000) == 0 && m.device->scheduler().pending(Engine::Video) == 0);
  }
  CHECK(m.board.violations == 0);
}

// Requests held back by an await, a skipped one finishing in order, the payload check, ring space and a wedged device: the scheduler
// alone, driven as the execbuffer drives it.
void test_scheduler() {
  Machine m(kGm45);
  IntelGen4I915Scheduler& s = m.device->scheduler();
  File file(m);
  const uint32_t batch = file.batch();
  SharedPointer<IntelMemI915Object> b = file.object(batch);
  // Bind the batch through a real execbuffer once, to learn its address.
  CHECK(file.exec({batch}, u::kI915ExecRender) == 0 && file.wait(batch, 1'000'000'000) == 0);
  const uint32_t address = static_cast<uint32_t>(file.offset_of(0, 0));
  const size_t ran = m.board.batch_starts.size();

  SharedPointer<IntelMemI915Context> ctx;
  CHECK(file.file.contexts().lookup(0, &ctx) == 0);
  I915ExecEngines engines(m.board.arena);
  CHECK(engines.engines.push_back(pack_engine(0, 0)));
  I915RequestParams params;
  const uint32_t payload[2] = {0x18800180u, address};

  // A request waiting for a standalone fence stays off the ring; the one behind it waits too (in order); both run once it signals.
  SharedPointer<IntelMemDmaFence> gate = SharedPointer<IntelMemDmaFence>::make(m.board.arena, m.board.arena, true);
  I915RequestSlot first, second;
  CHECK(s.create_request(*ctx, engines, 0, params, &first) == 0 && first.fence);
  CHECK(s.await(first, gate, false) == 0);
  CHECK(s.emit(first, ArrayView<const uint32_t>(payload, 2)) == 0);
  CHECK(s.emit(first, ArrayView<const uint32_t>(payload, 2)) == -err::kInval);   // one batch per request
  s.queue(first, false, SharedPointer<I915RequestResources>());
  CHECK(s.create_request(*ctx, engines, 0, params, &second) == 0);
  CHECK(s.emit(second, ArrayView<const uint32_t>(payload, 2)) == 0);
  s.queue(second, false, SharedPointer<I915RequestResources>());
  s.pump();
  CHECK(m.board.batch_starts.size() == ran && s.pending(Engine::Render) == 2 && s.on_ring(Engine::Render) == 0);
  CHECK(!first.fence->signaled() && !second.fence->signaled());
  // Ring space holds back what waits in the queue, and names the oldest request.
  SharedPointer<IntelMemDmaFence> oldest;
  uint32_t free_bytes = 0, outstanding = 0;
  CHECK(m.core->ring_space(Engine::Render, &free_bytes, &outstanding) == MemStatus::Ok);
  CHECK(s.ring_space(*ctx, engines, 0, &oldest) == free_bytes - 2 * IntelGen4I915Scheduler::kRequestBytes && oldest.get() == first.fence.get());
  CHECK(gate->signal());
  s.pump();
  CHECK(m.board.batch_starts.size() == ran + 2 && first.fence->signaled() && second.fence->signaled() && !first.fence->failed());
  // A submit fence of a request already on the other ring is satisfied once it is there; a same-engine fence on the ring likewise.
  // A skipped request signals failed, in order behind the one before it.
  I915RequestSlot ok, skipped;
  CHECK(s.create_request(*ctx, engines, 0, params, &ok) == 0 && s.emit(ok, ArrayView<const uint32_t>(payload, 2)) == 0);
  CHECK(s.create_request(*ctx, engines, 0, params, &skipped) == 0);
  s.queue(skipped, true, SharedPointer<I915RequestResources>());
  CHECK(!skipped.fence->signaled());   // behind `ok`, which is still building
  s.queue(ok, false, SharedPointer<I915RequestResources>());
  CHECK(ok.fence->signaled() && !ok.fence->failed() && skipped.fence->signaled() && skipped.fence->failed());
  // A request queued without a batch is not run.
  I915RequestSlot empty;
  CHECK(s.create_request(*ctx, engines, 0, params, &empty) == 0);
  s.queue(empty, false, SharedPointer<I915RequestResources>());
  CHECK(empty.fence->signaled() && empty.fence->failed());
  // Payload and engine checks.
  I915RequestSlot bad;
  CHECK(s.create_request(*ctx, engines, 0, params, &bad) == 0);
  const uint32_t other[2] = {0x18800000u, address};
  const uint32_t three[3] = {0x18800180u, address, 0};
  const uint32_t misaligned[2] = {0x18800180u, address + 4};
  CHECK(s.emit(bad, ArrayView<const uint32_t>(other, 2)) == -err::kInval);
  CHECK(s.emit(bad, ArrayView<const uint32_t>(three, 3)) == -err::kInval);
  CHECK(s.emit(bad, ArrayView<const uint32_t>(misaligned, 2)) == -err::kInval);
  CHECK(s.await(bad, SharedPointer<IntelMemDmaFence>(), false) == -err::kInval);
  s.queue(bad, true, SharedPointer<I915RequestResources>());
  I915RequestSlot none;
  CHECK(s.emit(none, ArrayView<const uint32_t>(payload, 2)) == -err::kInval);   // unknown token
  I915ExecEngines copy(m.board.arena);
  CHECK(copy.engines.push_back(pack_engine(1, 0)));   // no blitter ring here
  CHECK(s.create_request(*ctx, copy, 0, params, &none) == -err::kInval);
  CHECK(s.create_request(*ctx, engines, 1, params, &none) == -err::kInval);   // no second batch
  // Secure batches (bit 8 clear) run privileged.
  I915RequestSlot secure;
  const uint32_t privileged[2] = {0x18800080u, address};
  CHECK(s.create_request(*ctx, engines, 0, params, &secure) == 0 && s.emit(secure, ArrayView<const uint32_t>(privileged, 2)) == 0);
  s.queue(secure, false, SharedPointer<I915RequestResources>());
  CHECK(m.board.batch_starts.back().header == 0x18800080u && secure.fence->signaled());
  // A wedged device: new requests EIO, waiting ones fail.
  I915RequestSlot held;
  SharedPointer<IntelMemDmaFence> never = SharedPointer<IntelMemDmaFence>::make(m.board.arena, m.board.arena, true);
  CHECK(s.create_request(*ctx, engines, 0, params, &held) == 0 && s.await(held, never, false) == 0);
  CHECK(s.emit(held, ArrayView<const uint32_t>(payload, 2)) == 0);
  s.queue(held, false, SharedPointer<I915RequestResources>());
  CHECK(!held.fence->signaled());
  m.device->state().set_terminally_wedged(true);
  s.pump();
  CHECK(held.fence->signaled() && held.fence->failed());
  CHECK(s.create_request(*ctx, engines, 0, params, &none) == -err::kIo);
  CHECK(file.exec({batch}, u::kI915ExecRender, 3) == -err::kIo);
}

// A hang: the request does not complete, the scheduler's periodic check finds it, the core recovers, the request's fence fails, the
// reset is counted, and GET_RESET_STATS names the context guilty; the request behind it and new work run.
void test_hang() {
  Machine m(kIlkDesktop);
  File file(m);
  IntelGen4I915Scheduler& s = m.device->scheduler();
  const uint32_t batch = file.batch();
  // No logical contexts before Gen6 (10.5): CONTEXT_CREATE is ENODEV as in i915, so the default context carries the work.
  u::I915GemContextCreateExt create{};
  CHECK(file.file.contexts().context_create(&create, m.caller, m.user) == -err::kNoDev);
  const uint32_t ctx = 0;
  m.board.hang = true;
  CHECK(file.exec({batch}, u::kI915ExecRender, 0, 0, ctx) == 0);
  CHECK(file.wait(batch, 1'000'000) == -err::kTime);   // still running
  CHECK(s.on_ring(Engine::Render) == 1);
  // The first check takes a sample; the second, kHangCheckUs later, finds the ring stalled and recovers.
  m.board.rig.time.advance(IntelGen4I915Scheduler::kHangCheckUs);
  m.device->service();
  m.board.hang = false;
  m.board.rig.time.advance(IntelGen4I915Scheduler::kHangCheckUs);
  m.device->service();
  CHECK(m.core->recoveries() == 1 && m.device->state().reset_count() == 1);
  CHECK(file.wait(batch, 1'000'000) == 0 && s.pending(Engine::Render) == 0);
  u::I915ResetStats stats{};
  stats.ctx_id = ctx;
  IntelMemCaller admin{};
  admin.sys_admin = true;
  CHECK(file.file.contexts().reset_stats(&stats, admin) == 0);
  CHECK(stats.reset_count == 1 && stats.batch_active == 1 && stats.batch_pending == 0);
  // Another file's default context was not running: neither guilty nor pending.
  File other(m);
  stats = u::I915ResetStats{};
  CHECK(other.file.contexts().reset_stats(&stats, admin) == 0 && stats.reset_count == 1 && stats.batch_active == 0 && stats.batch_pending == 0);
  // New work after the recovery.
  CHECK(file.exec({batch}, u::kI915ExecRender, 1, 0, ctx) == 0 && file.wait(batch, 1'000'000'000) == 0);
  CHECK(!m.device->state().terminally_wedged());
}

// Several files submitting and waiting from several threads at once (the scheduler's, GEM's and the core's locks together).
void test_threads() {
  Machine m(kG45);
  constexpr int kThreads = 4, kCalls = 25;
  std::vector<std::thread> threads;
  int errors[kThreads] = {};
  std::vector<std::unique_ptr<File>> files;
  for (int t = 0; t < kThreads; ++t) {
    files.push_back(std::make_unique<File>(m));
    m.user.map(kUserBuf + 0x100000 * (t + 1), 0x400);
  }
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      File& f = *files[t];
      const uint32_t batch = f.batch();
      for (int i = 0; i < kCalls; ++i) {
        const uint64_t base = kUserBuf + 0x100000 * (t + 1);
        u::I915GemExecObject2 e{};
        e.handle = batch;
        if (!m.user.put(base, e)) ++errors[t];
        u::I915GemExecbuffer2 a{};
        a.buffers_ptr = base;
        a.buffer_count = 1;
        a.flags = (i & 1) ? u::kI915ExecBsd : u::kI915ExecRender;
        if (f.file.execbuffer(&a, m.caller, m.user, false) != 0) ++errors[t];
        if (f.wait(batch, 1'000'000'000) != 0) ++errors[t];
      }
    });
  }
  for (std::thread& t : threads) t.join();
  for (int t = 0; t < kThreads; ++t) CHECK(errors[t] == 0);
  CHECK(m.board.batch_starts.size() == size_t{kThreads} * kCalls && m.board.violations == 0);
  CHECK(m.device->scheduler().pending(Engine::Render) == 0 && m.device->scheduler().pending(Engine::Video) == 0);
  files.clear();
}

// The device's own failures: missing parts, a stopped core, no room in the GGTT.
void test_device_failures() {
  IntelGen4Board board(kGm45);
  FakeIntelMemSyncFiles files(board.arena);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  IntelGen4I915Config c;
  c.core = core.get();
  c.allocator = &board.arena;
  c.time = &board.rig.time;
  c.sync_files = &files;
  c.system_memory_bytes = 1u << 30;
  MemStatus status = MemStatus::Ok;
  CHECK(!IntelGen4I915Device::create(c, &status) && status == MemStatus::NotReady);
  CHECK(core->start() == MemStatus::Ok);
  IntelGen4I915Config missing = c;
  missing.sync_files = nullptr;
  CHECK(!IntelGen4I915Device::create(missing, &status) && status == MemStatus::BadArgument);
  missing = c;
  missing.system_memory_bytes = 0;
  CHECK(!IntelGen4I915Device::create(missing, &status) && status == MemStatus::BadArgument);
  // The range is given back by a failed creation and by the device going away: a second device gets it again.
  {
    UniquePointer<IntelGen4I915Device> d = IntelGen4I915Device::create(c, &status);
    CHECK(d && status == MemStatus::Ok);
    CHECK(!IntelGen4I915Device::create(c, &status) && status == MemStatus::Busy);
  }
  UniquePointer<IntelGen4I915Device> again = IntelGen4I915Device::create(c, &status);
  CHECK(again && status == MemStatus::Ok);
  again.reset();
  core->stop();
}

}  // namespace

int main() {
  test_facts();
  test_getparam();
  test_user_range();
  test_storage();
  test_bindings();
  for (uint16_t id : {k965G, kGm45, kIlkMobile}) test_execbuffer(id);
  test_scheduler();
  test_hang();
  test_threads();
  test_device_failures();
  if (g_failed == 0) printf("IntelGen4I915Test: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
