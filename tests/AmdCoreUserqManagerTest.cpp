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

// Host test of user queues end to end (AmdgpuCore.md 10.11, 9.10): the seq64 fence-slot area (lowest first, zeroed, exhaustion,
// reuse, the read-only mapping into a process VM, allocation from several threads), CREATE with every step checked against a
// platform and MES model (doorbell slot, MQD properties, the process and gang contexts, the write-pointer GART mapping, ADD_QUEUE's
// fields, queue IDs, firmware context indices), a failure at every step with everything undone, FREE (ENOENT, REMOVE_QUEUE, a failed
// removal asking for a reset, the wait for the last fence), USERQ_SIGNAL fences signalled by the end-of-pipe interrupt, USERQ_WAIT's
// pairs, the hang watchdog, queue-ID exhaustion, and AmdCoreMesUserq against the MES model.
#include <stdio.h>
#include <stdlib.h>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdCoreMes.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqManager.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_core;
using namespace hardware::amd_core::userq;
using amdcoretest::FakeAmdCoreMes;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSeqGpu = 0x8000'0000, kSeqPhys = 0x1'2000'0000, kSeqVa = 0x7FFF'FFA0'0000ull;
constexpr uint32_t kDoorbellHandle = 5, kDoorbellFirstSlot = 0x400;

IpVersion gc(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

struct Space final : IUserqAddressSpace {
  bool covered(uint64_t first, uint64_t last) override {
    for (auto& r : ranges)
      if (first >= r.first && last <= r.second) return true;
    return false;
  }
  uint64_t fold(uint64_t va) const override { return va & 0x0000'FFFF'FFFF'FFFFull; }
  std::vector<std::pair<uint64_t, uint64_t>> ranges;
};

struct Platform final : IUserqPlatform {
  IUserqAddressSpace& address_space() override { return space; }
  UserqGfxShadowInfo gfx_shadow_info() override { return shadow; }
  uint32_t mqd_bytes(uint32_t ip) override { return ip < 3 ? mqd_sizes[ip] : 0; }
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (fail == "copy") return false;
    auto it = user.find(address);
    if (it == user.end() || it->second.size() < out.size()) return false;
    for (size_t i = 0; i < out.size(); ++i) out[i] = it->second[i];
    return true;
  }
  int read_wptr(uint64_t wptr_va, uint64_t* value) override {
    if (wptr_read_error != 0) return wptr_read_error;
    auto it = user.find(wptr_va);
    if (it == user.end() || it->second.size() < 8) return -22;   // no buffer mapped there
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t{it->second[i]} << (8 * i);
    *value = v;
    return 0;
  }
  bool pin_doorbell(uint32_t handle, uint64_t* bytes, uint32_t* first) override {
    if (handle != kDoorbellHandle) return false;
    ++pins;
    *bytes = doorbell_bytes;
    *first = kDoorbellFirstSlot;
    return true;
  }
  void unpin_doorbell(uint32_t handle) override {
    CHECK(handle == kDoorbellHandle);
    --pins;
  }
  bool allocate_gtt(uint64_t bytes, UserqBuffer* out) override {
    ++gtt_calls;
    if (fail_gtt_at == gtt_calls) return false;
    auto buffer = std::make_unique<std::vector<uint8_t>>(bytes, 0);
    out->cpu = ByteView(buffer->data(), buffer->size());
    out->gpu_address = next_gtt;
    out->handle = next_gtt;
    next_gtt += (bytes + 0xFFF) & ~0xFFFull;
    gtt[out->handle] = std::move(buffer);
    sizes.push_back(bytes);
    return true;
  }
  void free_gtt(const UserqBuffer& b) override { CHECK(gtt.erase(b.handle) == 1); }
  int map_wptr(uint64_t wptr_va, uint64_t* mc, uint64_t* handle) override {
    if (wptr_error != 0) return wptr_error;
    *mc = 0x9000'0000 + (wptr_va & 0xFFF);
    *handle = ++next_wptr;
    wptr_maps.insert(*handle);
    return 0;
  }
  void unmap_wptr(uint64_t handle) override { CHECK(wptr_maps.erase(handle) == 1); }
  int build_mqd(const UserqMqdProperties& p, ByteView mqd) override {
    built.push_back(p);
    CHECK(mqd.size() == mqd_sizes[p.ip_type]);
    if (mqd.size() >= 4) mqd[0] = 0xAB;
    return mqd_error;
  }
  void request_reset() override { ++resets; }

  void write_user64(uint64_t address, uint64_t v) {
    std::vector<uint8_t> b(8);
    for (int i = 0; i < 8; ++i) b[i] = static_cast<uint8_t>(v >> (8 * i));
    user[address] = b;
  }

  Space space;
  UserqGfxShadowInfo shadow{0x10000, 0x8000};
  uint32_t mqd_sizes[3] = {2048, 2048, 1024};
  std::map<uint64_t, std::vector<uint8_t>> user;
  uint64_t doorbell_bytes = 4096;
  int pins = 0, resets = 0, gtt_calls = 0, fail_gtt_at = 0, wptr_error = 0, mqd_error = 0, wptr_read_error = 0;
  std::string fail;
  uint64_t next_gtt = 0x4000'0000, next_wptr = 0;
  std::map<uint64_t, std::unique_ptr<std::vector<uint8_t>>> gtt;
  std::vector<uint64_t> sizes;
  std::set<uint64_t> wptr_maps;
  std::vector<UserqMqdProperties> built;
};

struct Mes final : IUserqMes {
  int add_queue(MesUserQueue& q, uint32_t flags) override {
    q.gang_priority = flags & 3;
    added.push_back(q);
    return add_error;
  }
  int remove_queue(uint32_t doorbell, uint64_t gang, MesQueueType type, bool ci, uint32_t gi) override {
    removed.push_back({doorbell, gang});
    last_remove_type = type;
    last_ci = ci;
    last_gi = gi;
    if (remove_fail_at >= 0 && removed.size() == static_cast<size_t>(remove_fail_at) + 1) return kEtimedout;
    return remove_error;
  }
  bool context_indices() const override { return indices; }
  std::vector<MesUserQueue> added;
  std::vector<std::pair<uint32_t, uint64_t>> removed;
  MesQueueType last_remove_type = MesQueueType::kCompute;
  bool last_ci = false, indices = false;
  uint32_t last_gi = 0;
  int add_error = 0, remove_error = 0;
  int remove_fail_at = -1;   // the removal with this index (0-based, over the whole run) fails with ETIMEDOUT
};

struct Rig {
  Rig() : seq_memory(AmdCoreSeq64::kSlots, 0xDEAD) {
    seq = std::make_unique<AmdCoreSeq64>(ArrayView<uint64_t>(seq_memory.data(), seq_memory.size()), kSeqGpu, kSeqPhys, kSeqVa);
    device = std::make_unique<AmdCoreUserqDevice>(arena, *seq, time);
    platform.space.ranges = {{0x10'0000, 0x20'0000 - 1}, {0x30'0000, 0x30'1000 - 1}};
    platform.write_user64(0x40'0000, 0x20'0000);                 // compute MQD input: eop_va
    platform.space.ranges.push_back({0x20'0000, 0x20'0800 - 1});  // the EOP buffer
    UserqProcess process;
    process.pasid = 0x8001;
    process.page_table_base = 0xF0'0012'3001ull;
    process.va_end_pages = (1ull << 36) - 1;
    AmdCoreUserqManager::Config config;
    config.timeouts_us[kIpCompute] = 5000;
    manager = std::make_unique<AmdCoreUserqManager>(arena, *device, platform, mes, process, config);
  }
  UserqIn compute(uint32_t doorbell_offset = 2) {
    UserqIn in;
    in.op = kOpCreate;
    in.ip_type = kIpCompute;
    in.doorbell_handle = kDoorbellHandle;
    in.doorbell_offset = doorbell_offset;
    in.queue_va = 0x10'0000;
    in.queue_size = 0x1'0000;
    in.rptr_va = 0x30'0000;
    in.wptr_va = 0x30'0008;
    in.mqd = 0x40'0000;
    in.mqd_size = kMqdComputeBytes;
    return in;
  }
  // Everything a queue holds is given back (the process context stays with the process).
  bool all_released() const {
    return platform.pins == 0 && platform.wptr_maps.empty() && seq->used() == 0 && device->registered() == 0 &&
           device->doorbells().size() == 0 && platform.gtt.size() == (manager->has_process_context() ? 1u : 0u) &&
           device->context_indices().used_gangs() == 0;
  }
  drivertest::DmaArena arena;
  drivertest::FakeDriverTime time;
  std::vector<uint64_t> seq_memory;
  std::unique_ptr<AmdCoreSeq64> seq;
  std::unique_ptr<AmdCoreUserqDevice> device;
  Platform platform;
  Mes mes;
  std::unique_ptr<AmdCoreUserqManager> manager;
};

void test_seq64() {
  std::vector<uint64_t> memory(AmdCoreSeq64::kSlots, 0x5555);
  AmdCoreSeq64 seq(ArrayView<uint64_t>(memory.data(), memory.size()), kSeqGpu, kSeqPhys, kSeqVa);
  CHECK(seq.valid() && AmdCoreSeq64::kSlots == 262144 && AmdCoreSeq64::kPages == 512);
  const auto a = seq.allocate(), b = seq.allocate();
  CHECK(a && b && a->index == 0 && b->index == 1 && memory[0] == 0 && memory[1] == 0 && memory[2] == 0x5555);
  CHECK(a->va == kSeqVa && b->va == kSeqVa + 8 && b->gpu_address == kSeqGpu + 8 && seq.used() == 2);
  memory[1] = 77;
  CHECK(seq.read(1) == 77 && seq.read(AmdCoreSeq64::kSlots) == 0);
  seq.free(0);
  seq.free(0);   // twice: nothing more happens
  seq.free(AmdCoreSeq64::kSlots);
  CHECK(seq.used() == 1 && seq.allocate()->index == 0);
  // Exhaustion and reuse of a freed slot in the middle.
  uint32_t got = 2;
  while (seq.allocate()) ++got;
  CHECK(got == AmdCoreSeq64::kSlots && seq.used() == AmdCoreSeq64::kSlots);
  seq.free(200000);
  memory[200000] = 9;
  const auto again = seq.allocate();
  CHECK(again && again->index == 200000 && memory[200000] == 0 && !seq.allocate());

  // Not valid: a short mapping or unaligned addresses.
  std::vector<uint64_t> small(100);
  CHECK(!AmdCoreSeq64(ArrayView<uint64_t>(small.data(), small.size()), kSeqGpu, kSeqPhys, kSeqVa).valid());
  CHECK(!AmdCoreSeq64(ArrayView<uint64_t>(memory.data(), memory.size()), kSeqGpu + 8, kSeqPhys, kSeqVa).valid());
  AmdCoreSeq64 bad(ArrayView<uint64_t>(memory.data(), memory.size()), kSeqGpu, kSeqPhys, kSeqVa + 0x100);
  CHECK(!bad.valid() && !bad.allocate());

  // The read-only mapping into a process VM.
  drivertest::DmaArena arena;
  AddressingProfile profile;
  PageTableGeometry geometry;
  CHECK(addressing_profile(GmcGeneration::kGc11, gc(11, 0, 0), &profile) && page_table_geometry(GmcGeneration::kGc11, gc(11, 0, 0), 0, &geometry));
  AmdCorePageFormat format(GmcGeneration::kGc11, profile, geometry, false, false);
  AmdCoreVm vm(arena, format);
  CHECK(vm.initialize() == VmError::kNone);
  const ReservedVa reserved = reserved_va(48);
  AmdCoreSeq64 area(ArrayView<uint64_t>(memory.data(), memory.size()), kSeqGpu, kSeqPhys, reserved.seq64_start);
  CHECK(area.map_into(vm, pte::kValid | pte::kReadable | pte::kWriteable | pte::kSystem) == VmError::kBadFlags);
  CHECK(area.map_into(vm, pte::kReadable | pte::kSystem) == VmError::kBadFlags);
  const uint64_t ro = pte::kValid | pte::kReadable | pte::kSystem | pte::kSnooped;
  CHECK(area.map_into(vm, ro) == VmError::kNone);
  CHECK(vm.translate(reserved.seq64_start + 0x1F'F008).value() == kSeqPhys + 0x1F'F008);
  CHECK(!vm.translate(reserved.seq64_start + AmdCoreSeq64::kBytes).has_value());
  CHECK(area.map_into(vm, ro) == VmError::kAlreadyMapped);
  CHECK(area.unmap_from(vm) && !vm.translate(reserved.seq64_start).has_value());
  CHECK(bad.map_into(vm, ro) == VmError::kNotReady && !bad.unmap_from(vm));

  // Several threads: every slot handed out once.
  std::vector<uint64_t> shared(AmdCoreSeq64::kSlots);
  AmdCoreSeq64 many(ArrayView<uint64_t>(shared.data(), shared.size()), kSeqGpu, kSeqPhys, kSeqVa);
  std::vector<std::vector<uint32_t>> taken(4);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 2000; ++i) {
        const auto s = many.allocate();
        if (!s) continue;
        if (i % 3 == 0) {
          many.free(s->index);
        } else {
          taken[t].push_back(s->index);
        }
      }
    });
  }
  for (auto& t : threads) t.join();
  std::set<uint32_t> all;
  size_t total = 0;
  for (auto& v : taken) {
    total += v.size();
    all.insert(v.begin(), v.end());
  }
  CHECK(all.size() == total && many.used() == total);
}

void test_create_compute() {
  Rig r;
  uint32_t id = 0;
  CHECK(r.manager->create(r.compute(), false, &id) == 0 && id == 1);
  const AmdCoreUserqQueue* q = r.manager->queue(1);
  CHECK(q != nullptr && q->ip_type() == kIpCompute);
  // Doorbell: the buffer's first slot plus the offset in 64-bit units.
  CHECK(q->doorbell_index() == kDoorbellFirstSlot + 4 && r.platform.pins == 1);
  CHECK(r.device->doorbells().find(kDoorbellFirstSlot + 4).value() == q->global_id());
  // The fence slot from the seq64 area.
  CHECK(q->fence_slot().index == 0 && q->fence_slot().gpu_address == kSeqGpu && r.seq->used() == 1);
  // MQD buffer (2048 + 32 rounded to pages), process context, gang context.
  CHECK(r.platform.sizes == std::vector<uint64_t>({4096 * 1, 4096, 4096}));
  CHECK(r.platform.sizes[0] == mes_mqd_buffer_bytes(2048).value());
  CHECK(r.manager->has_process_context());
  // The MQD properties for the GFX family unit.
  CHECK(r.platform.built.size() == 1);
  const UserqMqdProperties& p = r.platform.built[0];
  CHECK(p.ip_type == kIpCompute && p.queue_va == 0x10'0000 && p.queue_bytes == 0x1'0000 && p.rptr_va == 0x30'0000 && p.wptr_va == 0x30'0008);
  CHECK(p.mqd_gpu_address == q->mqd_gpu_address() && p.doorbell_index == kDoorbellFirstSlot + 4 && p.fence_address == kSeqGpu);
  CHECK(p.eop_va == 0x20'0000 && p.priority == 0 && !p.secure);
  CHECK(r.platform.gtt[q->mqd_gpu_address()]->at(0) == 0xAB);
  // ADD_QUEUE.
  CHECK(r.mes.added.size() == 1);
  const MesUserQueue a = r.mes.added[0];
  CHECK(a.pasid == 0x8001 && a.page_table_base == 0xF0'0012'3001ull && a.va_end_pages == (1ull << 36) - 1);
  CHECK(a.process_context_address == r.manager->process_context_address() && a.gang_context_address == q->gang_context_address());
  CHECK(a.doorbell_offset == kDoorbellFirstSlot + 4 && a.mqd_address == q->mqd_gpu_address() && a.wptr_mc_address == 0x9000'0008);
  CHECK(a.wptr_va == 0x30'0008 && a.type == MesQueueType::kCompute && a.ring_size_dwords == 0x4000 && !a.tmz && !a.context_indices);
  CHECK(q->wptr_mc_address() == 0x9000'0008);

  // A second queue: the next ID, its own doorbell and slot, the same process context.
  UserqIn second = r.compute(3);
  second.flags = kPriorityLow | kFlagSecure;
  CHECK(r.manager->create(second, false, &id) == 0 && id == 2);
  CHECK(r.platform.sizes.size() == 5 && r.mes.added[1].process_context_address == a.process_context_address);
  CHECK(r.mes.added[1].tmz && r.mes.added[1].gang_priority == kPriorityLow && r.platform.built[1].secure);
  CHECK(r.manager->queue(2)->fence_slot().index == 1 && r.device->registered() == 2 && r.manager->count() == 2);
  // The same doorbell twice: EBUSY, everything of the second attempt undone.
  CHECK(r.manager->create(r.compute(3), false, &id) == kEbusy && r.manager->count() == 2 && r.seq->used() == 2 && r.platform.pins == 2);

  // FREE.
  CHECK(r.manager->free(7) == kEnoent && r.manager->free(0) == kEnoent);
  CHECK(r.manager->free(1) == 0 && r.manager->count() == 1);
  CHECK(r.mes.removed.size() == 1 && r.mes.removed[0].first == kDoorbellFirstSlot + 4 && r.mes.last_remove_type == MesQueueType::kCompute);
  CHECK(!r.device->doorbells().find(kDoorbellFirstSlot + 4).has_value() && r.seq->used() == 1);
  // The freed ID is reused.
  CHECK(r.manager->create(r.compute(2), false, &id) == 0 && id == 1);
  UserqIn free_in;
  free_in.op = kOpFree;
  free_in.queue_id = 2;
  CHECK(r.manager->ioctl(free_in, false, nullptr) == 0);
  free_in.flags = 1;   // FREE with another field set
  CHECK(r.manager->ioctl(free_in, false, nullptr) == kEinval);
  free_in.flags = 0;
  free_in.queue_id = 1;
  CHECK(r.manager->ioctl(free_in, false, nullptr) == 0);
  CHECK(r.all_released() && r.manager->count() == 0);
}

void test_create_gfx_sdma() {
  Rig r;
  // GFX: shadow and CSA from the MQD input, sizes from the shadow-info query.
  r.platform.write_user64(0x41'0000, 0);
  std::vector<uint8_t> gfx(16);
  for (int i = 0; i < 8; ++i) gfx[i] = static_cast<uint8_t>(uint64_t{0x50'0000} >> (8 * i));
  for (int i = 0; i < 8; ++i) gfx[8 + i] = static_cast<uint8_t>(uint64_t{0x60'0000} >> (8 * i));
  r.platform.user[0x41'0000] = gfx;
  r.platform.space.ranges.push_back({0x50'0000, 0x50'0000 + 0x10000 - 1});
  r.platform.space.ranges.push_back({0x60'0000, 0x60'0000 + 0x8000 - 1});
  UserqIn in = r.compute(6);
  in.ip_type = kIpGfx;
  in.mqd = 0x41'0000;
  in.mqd_size = kMqdGfxBytes;
  in.flags = kPriorityHigh;
  uint32_t id = 0;
  CHECK(r.manager->create(in, false, &id) == kEacces);   // high priority needs the permission
  CHECK(r.manager->create(in, true, &id) == 0);
  CHECK(r.platform.built.back().shadow_va == 0x50'0000 && r.platform.built.back().csa_va == 0x60'0000);
  CHECK(r.mes.added.back().type == MesQueueType::kGfx && r.mes.added.back().gang_priority == kPriorityHigh);
  // The CSA one byte short of its mapping: EINVAL.
  r.platform.shadow.csa_bytes = 0x8001;
  in.doorbell_offset = 7;
  CHECK(r.manager->create(in, true, &id) == kEinval);
  r.platform.shadow.csa_bytes = 0x8000;
  // SDMA: the CSA of 32 bytes; SECURE without TMZ is refused for SDMA only.
  std::vector<uint8_t> sdma(8);
  for (int i = 0; i < 8; ++i) sdma[i] = static_cast<uint8_t>(uint64_t{0x60'0000} >> (8 * i));
  r.platform.user[0x42'0000] = sdma;
  UserqIn s = r.compute(8);
  s.ip_type = kIpDma;
  s.mqd = 0x42'0000;
  s.mqd_size = kMqdSdmaBytes;
  s.flags = kFlagSecure;
  CHECK(r.manager->create(s, false, &id) == kEinval);
  s.flags = 0;
  CHECK(r.manager->create(s, false, &id) == 0 && r.mes.added.back().type == MesQueueType::kSdma);
  CHECK(r.platform.built.back().csa_va == 0x60'0000 && r.platform.sizes.back() == 4096);
  CHECK(r.manager->free(id) == 0 && r.mes.last_remove_type == MesQueueType::kSdma);
}

void test_create_failures() {
  struct Case {
    const char* name;
    std::function<void(Rig&, UserqIn&)> setup;
    int expected;
  };
  const std::vector<Case> cases = {
      {"no MQD for the IP", [](Rig& r, UserqIn&) { r.platform.mqd_sizes[kIpCompute] = 0; }, kEinval},
      {"seq64 full", [](Rig& r, UserqIn&) { while (r.seq->allocate()) {} }, kEnospc},
      {"ring outside the VM", [](Rig&, UserqIn& in) { in.queue_size = 0x10'0000 * 2; }, kEinval},
      {"rptr outside", [](Rig&, UserqIn& in) { in.rptr_va = 0x30'1000; }, kEinval},
      {"wptr outside", [](Rig&, UserqIn& in) { in.wptr_va = 0x30'1000; }, kEinval},
      {"unknown doorbell handle", [](Rig&, UserqIn& in) { in.doorbell_handle = 6; }, kEinval},
      {"doorbell past its buffer", [](Rig&, UserqIn& in) { in.doorbell_offset = 512; }, kEinval},
      {"MQD copy faults", [](Rig& r, UserqIn&) { r.platform.fail = "copy"; }, kEfault},
      {"MQD size wrong", [](Rig&, UserqIn& in) { in.mqd_size = 16; }, kEinval},
      {"EOP outside", [](Rig& r, UserqIn&) { r.platform.write_user64(0x40'0000, 0x70'0000); }, kEinval},
      {"no memory for the MQD", [](Rig& r, UserqIn&) { r.platform.fail_gtt_at = 1; }, kEnomem},
      {"no memory for the process context", [](Rig& r, UserqIn&) { r.platform.fail_gtt_at = 2; }, kEnomem},
      {"no memory for the gang context", [](Rig& r, UserqIn&) { r.platform.fail_gtt_at = 3; }, kEnomem},
      {"MQD build fails", [](Rig& r, UserqIn&) { r.platform.mqd_error = -22; }, -22},
      {"wptr not mappable", [](Rig& r, UserqIn&) { r.platform.wptr_error = -22; }, -22},
      {"ADD_QUEUE fails", [](Rig& r, UserqIn&) { r.mes.add_error = kEtimedout; }, kEtimedout},
  };
  for (const Case& c : cases) {
    Rig r;
    UserqIn in = r.compute();
    c.setup(r, in);
    const bool seq_full = r.seq->used() != 0;
    uint32_t id = 99;
    const int got = r.manager->create(in, false, &id);
    if (got != c.expected) printf("case '%s': got %d\n", c.name, got);
    CHECK(got == c.expected && id == 99 && r.manager->count() == 0);
    CHECK(r.platform.pins == 0 && r.platform.wptr_maps.empty() && r.device->registered() == 0 && r.device->doorbells().size() == 0);
    CHECK(seq_full || r.seq->used() == 0);
    CHECK(r.platform.gtt.size() == (r.manager->has_process_context() ? 1u : 0u));
    // ADD_QUEUE failed: nothing to remove.
    CHECK(r.mes.removed.empty());
  }
  {
    // Queue IDs run out at 512: EBUSY, and the queue that was added is removed again.
    Rig r;
    r.platform.doorbell_bytes = 8 * 600;
    uint32_t id = 0;
    for (uint32_t i = 0; i < kMaxQueues; ++i) CHECK(r.manager->create(r.compute(i), false, &id) == 0);
    CHECK(id == kMaxQueues);
    CHECK(r.manager->create(r.compute(kMaxQueues), false, &id) == kEbusy && r.mes.removed.size() == 1);
    CHECK(r.manager->count() == kMaxQueues && r.seq->used() == kMaxQueues && r.platform.pins == int(kMaxQueues));
    r.manager.reset();   // closing the file frees every queue
    CHECK(r.mes.removed.size() == kMaxQueues + 1 && r.platform.pins == 0 && r.seq->used() == 0 && r.platform.gtt.empty());
  }
}

void test_context_indices_and_remove_failure() {
  Rig r;
  r.mes.indices = true;
  uint32_t a = 0, b = 0;
  CHECK(r.manager->create(r.compute(2), false, &a) == 0 && r.manager->create(r.compute(3), false, &b) == 0);
  CHECK(r.mes.added[0].context_indices && r.mes.added[0].process_index == 0 && r.mes.added[0].gang_index == 0);
  CHECK(r.mes.added[1].process_index == 0 && r.mes.added[1].gang_index == 1);
  CHECK(r.device->context_indices().used_processes() == 1 && r.device->context_indices().used_gangs() == 2);
  // A removal the MES refuses: the error is returned, a reset is asked for, and the queue is gone anyway.
  r.mes.remove_error = kEtimedout;
  CHECK(r.manager->free(a) == kEtimedout && r.platform.resets == 1 && r.manager->count() == 1);
  CHECK(r.mes.last_ci && r.mes.last_gi == 0 && r.device->context_indices().used_gangs() == 1);
  r.mes.remove_error = 0;
  CHECK(r.manager->free(b) == 0 && r.platform.resets == 1 && r.device->context_indices().used_gangs() == 0);
  r.manager.reset();
  CHECK(r.device->context_indices().used_processes() == 0);
  // Index pools run out.
  AmdCoreMesContextIndices pool;
  for (uint32_t i = 0; i < kMesMaxGangIndices; ++i) CHECK(pool.allocate_gang().value() == i);
  CHECK(!pool.allocate_gang().has_value());
  pool.free_gang(300);
  pool.free_gang(9999);
  CHECK(pool.allocate_gang().value() == 300);
  for (uint32_t i = 0; i < kMesMaxProcessIndices; ++i) CHECK(pool.allocate_process().has_value());
  CHECK(!pool.allocate_process().has_value() && pool.used_processes() == kMesMaxProcessIndices);
}

void test_fences_and_watchdog() {
  Rig r;
  uint32_t id = 0;
  CHECK(r.manager->create(r.compute(), false, &id) == 0);
  const AmdCoreUserqQueue* q = r.manager->queue(id);
  const uint32_t doorbell = q->doorbell_index();
  const uint32_t slot = q->fence_slot().index;
  const AmdUserqSlotRef slot_ref = q->fence_slot_ref();
  CHECK(slot_ref && slot_ref->va() == q->fence_slot().va && slot_ref->context() != 0);
  // USERQ_SIGNAL: the write pointer read through the VM.
  AmdFenceRef f1, f2, f3, f4;
  uint64_t target = 0;
  CHECK(r.manager->signal(id, &f1, &target) == kEinval && !f1);   // nothing mapped at the write pointer yet
  r.platform.wptr_read_error = -14;
  CHECK(r.manager->signal(id, &f1, &target) == -14);
  r.platform.wptr_read_error = 0;
  CHECK(!r.manager->last_fence(id));
  r.platform.write_user64(0x30'0008, 100);
  CHECK(r.manager->signal(id, &f1, &target) == 0 && f1 && target == 100);
  r.platform.write_user64(0x30'0008, 260);
  CHECK(r.manager->signal(id, &f2, &target) == 0 && f2 && target == 260 && f2.get() != f1.get());
  CHECK(r.manager->signal(9, &f3, &target) == kEnoent && !f3);
  CHECK(q->watchdog().armed() && q->watchdog().highest_target() == 260);
  CHECK(r.manager->last_fence(id).get() == f2.get() && !r.manager->last_fence(9));
  // Each fence carries the queue's slot and its value (what USERQ_WAIT hands out).
  CHECK(f1->user_queue_slot().get() == slot_ref.get() && f1->user_queue_value() == 100);
  CHECK(f2->user_queue_slot().get() == slot_ref.get() && f2->user_queue_value() == 260);
  CHECK(!f1->signaled() && !f2->signaled());
  // The CP reaches 150: fence 1 signals on the end-of-pipe interrupt.
  r.seq_memory[slot] = 150;
  CHECK(r.device->on_end_of_pipe(doorbell) == 1 && f1->signaled() && f1->error() == 0 && !f2->signaled());
  CHECK(r.device->on_end_of_pipe(doorbell + 2) == 0);   // another doorbell
  // No progress for the compute time-out (5 ms): the watchdog names the queue.
  uint32_t hung[4] = {};
  CHECK(r.device->expired(ArrayView<uint32_t>(hung, 4)) == 0);
  r.time.advance(5000);
  CHECK(r.device->expired(ArrayView<uint32_t>(hung, 4)) == 1 && hung[0] == q->global_id());
  // Progress without an interrupt counts too.
  r.seq_memory[slot] = 260;
  CHECK(r.device->expired(ArrayView<uint32_t>(hung, 4)) == 0 && f2->signaled() && !q->watchdog().armed());
  // A reset interrupt arms it again.
  CHECK(r.device->on_reset_interrupt(doorbell) && q->watchdog().armed() && !r.device->on_reset_interrupt(1));
  r.time.advance(5000);
  CHECK(r.device->expired(ArrayView<uint32_t>(hung, 4)) == 1);
  // A fence already reached when it is made signals at once.
  CHECK(r.manager->signal(id, &f3, &target) == 0 && f3->signaled());

  // FREE waits for the last fence up to the time-out, then fails the rest with ECANCELED.
  r.platform.write_user64(0x30'0008, 1000);
  CHECK(r.manager->signal(id, &f4, &target) == 0 && !f4->signaled());
  const uint64_t before = r.time.total_delay_us();
  CHECK(r.manager->free(id) == 0);
  CHECK(r.time.total_delay_us() - before == 5000 && f4->signaled() && f4->error() == kEcanceled);
  // The fences still name the slot: it stays taken until the last of them is gone.
  CHECK(r.seq->used() == 1);
  f1 = f2 = f3 = nullptr;
  CHECK(r.seq->used() == 1);
  f4 = nullptr;
  CHECK(r.seq->used() == 1);   // (slot_ref above)
}

void test_free_wait_succeeds() {
  Rig r;
  uint32_t id = 0;
  CHECK(r.manager->create(r.compute(), false, &id) == 0);
  r.platform.write_user64(0x30'0008, 64);
  {
    AmdFenceRef fence;
    uint64_t target = 0;
    CHECK(r.manager->signal(id, &fence, &target) == 0);
    r.seq_memory[r.manager->queue(id)->fence_slot().index] = 64;
    CHECK(r.manager->free(id) == 0 && r.time.total_delay_us() == 0 && fence->signaled() && fence->error() == 0);
  }
  CHECK(r.all_released());
}

// Slots held for USERQ_WAIT: kept until a later fence of the waiting queue has signalled, or the queue is freed; the slot of a freed
// queue is not reused while a waiter holds it.
void test_held_slots() {
  Rig r;
  uint32_t a = 0, b = 0;
  CHECK(r.manager->create(r.compute(2), false, &a) == 0 && r.manager->create(r.compute(4), false, &b) == 0);
  const uint32_t slot_a = r.manager->queue(a)->fence_slot().index;
  const uint32_t slot_b = r.manager->queue(b)->fence_slot().index;
  r.platform.write_user64(0x30'0008, 40);
  AmdFenceRef fa;
  uint64_t target = 0;
  CHECK(r.manager->signal(a, &fa, &target) == 0);
  // B waits for A's fence: B holds A's slot (once, however often it is given), unknown queues are EINVAL.
  {
    const AmdUserqSlotRef slots[3] = {fa->user_queue_slot(), fa->user_queue_slot(), nullptr};
    CHECK(r.manager->hold(b, ArrayView<const AmdUserqSlotRef>(slots, 3)) == 0 && r.manager->held(b) == 1);
    CHECK(r.manager->hold(77, ArrayView<const AmdUserqSlotRef>(slots, 1)) == kEinval && r.manager->held(77) == 0);
  }
  CHECK(r.manager->exists(b) && !r.manager->exists(77) && !r.manager->exists(0));
  // A is freed (its fence failed), and the test lets go of the fence: B still holds the slot, so it is not handed out again.
  CHECK(r.manager->free(a) == 0 && fa->error() == kEcanceled);
  fa = nullptr;
  CHECK(r.seq->used() == 2);
  uint32_t c = 0;
  CHECK(r.manager->create(r.compute(6), false, &c) == 0 && r.manager->queue(c)->fence_slot().index != slot_a);
  // B signals at 90; the held slot goes once B's slot reaches 90 (B is past its wait then), not before.
  r.platform.write_user64(0x30'0008, 90);
  AmdFenceRef fb;
  CHECK(r.manager->signal(b, &fb, &target) == 0 && r.manager->held(b) == 1);
  r.seq_memory[slot_b] = 89;
  CHECK(r.device->on_end_of_pipe(r.manager->queue(b)->doorbell_index()) == 0 && r.manager->held(b) == 1);
  r.seq_memory[slot_b] = 90;
  CHECK(r.device->on_end_of_pipe(r.manager->queue(b)->doorbell_index()) == 1 && r.manager->held(b) == 0);
  CHECK(r.seq->used() == 2);   // A's slot went back with B's hold on it
  fb = nullptr;
  // A slot held after the last signal stays until the queue is freed.
  const AmdUserqSlotRef c_slot[1] = {r.manager->queue(c)->fence_slot_ref()};
  CHECK(r.manager->hold(b, ArrayView<const AmdUserqSlotRef>(c_slot, 1)) == 0 && r.manager->held(b) == 1);
  CHECK(r.manager->free(b) == 0 && r.manager->free(c) == 0 && r.seq->used() == 1);   // c_slot still names C's slot
}

// --- AmdCoreMesUserq against the MES model --------------------------------------------------------------------------------------------

void test_mes_adapter() {
  CHECK(userq_errno_of(MesStatus::kOk) == 0 && userq_errno_of(MesStatus::kTimeout) == kEtimedout);
  CHECK(userq_errno_of(MesStatus::kBadRequest) == kEinval && userq_errno_of(MesStatus::kUnsupported) == kEopnotsupp);
  CHECK(userq_errno_of(MesStatus::kBusy) == kEbusy && userq_errno_of(MesStatus::kNoRoom) == kEbusy);
  CHECK(userq_errno_of(MesStatus::kNotReady) == kEnodev && userq_errno_of(MesStatus::kFailed) == kEio);
  CHECK(userq_errno_of(MesStatus::kNoWriteback) == kEio);

  constexpr uint64_t kWbGpu = 0x100000, kRingGpu = 0x200000;
  constexpr uint32_t kSlot = 0x16, kWords = 1024;
  drivertest::RegisterModel bar{"mmio", 0x40000 * 4};
  drivertest::RegisterModel doorbells{"doorbell", 0x1000};
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio{bar, time};
  std::vector<uint32_t> wb_memory(AmdCoreWriteback::kWords, 0), ring_memory(kWords, 0);
  AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu};
  FakeAmdCoreMes fake(bar, false);
  RingConfig c;
  c.type = RingType::kMes;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = kSlot;
  c.doorbell_64 = true;
  AmdCoreRing ring(c, ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, wb, mmio, &doorbells);
  CHECK(ring.init() == RingError::kNone);
  AmdCoreFences fences(wb, ring.fence_slot(), ring_defaults(RingType::kMes).hw_submissions, time);
  AmdCoreMes::Config config;
  config.generation = MesGeneration::kMes11;
  config.version_word = 0x2000 | 0x80;
  AmdCoreMes mes(ring, fences, config);
  fake.map(kWbGpu, wb_memory.data(), wb_memory.size());
  fake.map(kRingGpu, ring_memory.data(), ring_memory.size());
  fake.attach_ring(kRingGpu, kWords, ring.slot_address(ring.rptr_slot()));
  doorbells.define(kSlot * 4).width(8).on_write([&fake](uint64_t value) { fake.doorbell(value); });

  AmdCoreMesUserq adapter(mes, false);
  CHECK(!adapter.context_indices() && AmdCoreMesUserq(mes, true).context_indices());
  MesUserQueue q;
  q.pasid = 0x8002;
  q.process_context_address = 0x5000'0000;
  q.gang_context_address = 0x5000'1000;
  q.doorbell_offset = 0x404;
  q.mqd_address = 0x6000'0000;
  q.wptr_mc_address = 0x9000'0008;
  q.type = MesQueueType::kCompute;
  q.ring_size_dwords = 0x4000;
  CHECK(adapter.add_queue(q, kPriorityNormalHigh) == 0);
  CHECK(q.gang_priority == mes_priority_of_user_queue(mes.layout(), kPriorityNormalHigh));
  CHECK(fake.frames.size() >= 2);
  const FakeAmdCoreMes::Frame& a = fake.frames[fake.frames.size() - 2];
  CHECK(a.opcode == mes.layout().op_add_queue && a.dword(0x004) == 0x8002 && a.dword(0x044) == q.gang_priority && a.dword(0x048) == 0x404);
  CHECK(adapter.remove_queue(0x404, 0x5000'1000, MesQueueType::kCompute, false, 0) == 0);
  CHECK(fake.frames[fake.frames.size() - 2].opcode == mes.layout().op_remove_queue);
  // A gang index the firmware does not have: the frame is refused before it is sent.
  CHECK(adapter.remove_queue(0x404, 0x5000'1000, MesQueueType::kCompute, true, 512) == kEinval);
}

}  // namespace

// The queues come off the MES while the process's memory is evicted, and go back afterwards with the same ADD_QUEUE request.
void test_suspend_resume() {
  Rig r;
  uint32_t a = 0, b = 0, c = 0;
  CHECK(r.manager->create(r.compute(2), false, &a) == 0 && r.manager->create(r.compute(3), false, &b) == 0);
  CHECK(r.mes.added.size() == 2 && !r.manager->suspended());
  CHECK(r.manager->suspend() == 0 && r.manager->suspended() && r.mes.removed.size() == 2);
  CHECK(r.manager->suspend() == 0 && r.mes.removed.size() == 2);   // nested: nothing more to take off
  // A queue created while suspended is not added until the resume.
  CHECK(r.manager->create(r.compute(4), false, &c) == 0 && r.mes.added.size() == 2);
  r.manager->resume();
  CHECK(r.manager->suspended() && r.mes.added.size() == 2);       // still one suspension left
  r.manager->resume();
  CHECK(!r.manager->suspended() && r.mes.added.size() == 5);
  // The same requests as the first ADD_QUEUEs (the doorbells and MQDs of the queues).
  std::set<uint32_t> doorbells;
  for (size_t i = 2; i < 5; ++i) doorbells.insert(r.mes.added[i].doorbell_offset);
  CHECK(doorbells.size() == 3 && doorbells.count(r.mes.added[0].doorbell_offset) && doorbells.count(r.mes.added[1].doorbell_offset));
  CHECK(r.mes.added[2].mqd_address == r.mes.added[0].mqd_address || r.mes.added[2].mqd_address == r.mes.added[1].mqd_address);
  r.manager->resume();   // unbalanced: nothing happens
  CHECK(r.mes.added.size() == 5 && r.platform.resets == 0);
  // A removal the MES refuses: the queues already taken off go back, the error is returned and a reset asked for.
  r.mes.remove_fail_at = static_cast<int>(r.mes.removed.size()) + 1;   // the second of this call
  CHECK(r.manager->suspend() == kEtimedout && !r.manager->suspended());
  CHECK(r.mes.added.size() == 6 && r.platform.resets == 1);
  r.mes.remove_fail_at = -1;
  // A queue that cannot be added again asks for a reset and stays off (its free does not remove it again).
  CHECK(r.manager->suspend() == 0);
  const size_t removed = r.mes.removed.size();
  r.mes.add_error = kEtimedout;
  r.manager->resume();
  CHECK(r.platform.resets >= 2);
  r.mes.add_error = 0;
  // Freed while suspended: no removal (the queue is off already), everything released.
  CHECK(r.manager->suspend() == 0);
  const size_t before = r.mes.removed.size();
  CHECK(r.manager->free(a) == 0 && r.manager->free(b) == 0 && r.manager->free(c) == 0 && r.mes.removed.size() == before);
  r.manager->resume();
  CHECK(r.all_released() && removed <= r.mes.removed.size());
}

int main() {
  test_seq64();
  test_create_compute();
  test_create_gfx_sdma();
  test_create_failures();
  test_context_indices_and_remove_failure();
  test_fences_and_watchdog();
  test_free_wait_succeeds();
  test_held_slots();
  test_mes_adapter();
  test_suspend_resume();
  if (g_failed) {
    printf("AmdCoreUserqManagerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreUserqManagerTest: all passed\n");
  return 0;
}
