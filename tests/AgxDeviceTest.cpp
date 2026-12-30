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

// The asahi render node end to end (Agx.md 14, 17.1 to 17.5): a real AgxGpu brought up against the RTKit coprocessor model and the GPU
// firmware model, with an AgxDevice as its listener, driven only through AgxFile::ioctl() with argument blocks laid out at the offsets of
// 17.2 to 17.4 and a process memory model. Every ioctl's success path and its documented errors (EINVAL, ENOENT, ERANGE, EFAULT, ENODEV),
// GET_PARAMS against the identity, VM binds checked against the VM's page tables, timestamp objects in the firmware's window, submits of
// render and compute commands that reach the work-queue rings, KICKFW and pending_submissions, completion through the stamps and a Flag
// event, out-syncs signalled, in-syncs waited for, a failed in-fence, a crash failing the work in flight and refusing more, queue teardown
// with DestroyContext, and everything given back after detach and stop. All four firmware combinations.
#include <stdio.h>
#include <string.h>
#include <map>
#include <thread>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAgxAsc.hpp"
#include "FakeAgxFirmware.hpp"
#include "FakeAgxPowerTree.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

struct Counter final : IAgxCounter {
  uint64_t value = 0;
  uint64_t ticks() const override { return value; }
};

// The process: a few regions at made-up user addresses; anything else faults.
struct UserMemory final : IAgxUserMemory {
  std::map<uint64_t, std::vector<uint8_t>> regions;
  uint64_t next = 0x10000000;
  uint64_t add(const std::vector<uint8_t>& bytes) {
    const uint64_t at = next;
    next += (bytes.size() + 0xfff) & ~uint64_t{0xfff};
    next += 0x1000;   // a gap: reads across it fault
    regions[at] = bytes;
    return at;
  }
  std::vector<uint8_t>* find(uint64_t address, uint64_t bytes, uint64_t* offset) {
    for (auto& [base, data] : regions) {
      if (address >= base && address - base <= data.size() && bytes <= data.size() - (address - base)) {
        *offset = address - base;
        return &data;
      }
    }
    return nullptr;
  }
  Status read(uint64_t address, ByteView out) override {
    uint64_t offset = 0;
    std::vector<uint8_t>* data = find(address, out.size(), &offset);
    if (!data) return Status::Fault;
    memcpy(out.data(), data->data() + offset, out.size());
    return Status::Ok;
  }
  Status write(uint64_t address, ConstByteView in) override {
    uint64_t offset = 0;
    std::vector<uint8_t>* data = find(address, in.size(), &offset);
    if (!data) return Status::Fault;
    memcpy(data->data() + offset, in.data(), in.size());
    return Status::Ok;
  }
};

struct LogSink final : IAgxGpuListener {
  int crashes = 0;
  int lines = 0;
  void event(const AgxEventMessage&) override {}
  void log(AgxLogSource, AgxLogLevel, StringView, StringView) override { ++lines; }
  void crashed(ConstByteView) override { ++crashes; }
};

template <class T>
void put(std::vector<uint8_t>& b, size_t at, T v) {
  memcpy(b.data() + at, &v, sizeof(T));
}
template <class T>
T get(const std::vector<uint8_t>& b, size_t at) {
  T v;
  memcpy(&v, b.data() + at, sizeof(T));
  return v;
}

struct Combo {
  Soc soc;
  FirmwareLayout layout;
};
constexpr Combo kCombos[] = {
    {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V12_3}},
    {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V13_5}},
    {Soc::T8112, {GpuLayout::G14, FirmwareVersion::V13_5}},
    {Soc::T6022, {GpuLayout::G14X, FirmwareVersion::V13_5}},
};

uint64_t sign_extend44(uint64_t address) { return (address & (uint64_t{1} << 43)) ? address | ~((uint64_t{1} << 44) - 1) : address; }

struct Rig {
  Combo combo;
  DmaArena arena{512ull << 20};
  FakeDriverTime time;
  NullTlb tlb;
  FakeAgxAsc asc;
  RegisterModel sgx{"sgx", reg::kSgxBytes, nullptr, true};
  driver::DmaBuffer handoff, ttbs, pagetables;
  AgxPowerConfig power;
  FakeAgxFirmware firmware;
  Counter counter;
  LogSink logs;
  AgxGpu gpu{arena, time, tlb};
  AgxDevice device{arena, gpu, counter, &logs};
  UserMemory user;
  uint64_t base_device = 0, base_heap = 0;

  explicit Rig(Combo c) : combo(c), firmware(asc, c.layout.version >= FirmwareVersion::V13_0B4, device_control_message_bytes(c.layout)) {
    const ChipConfig& chip = chip_config(c.soc);
    for (uint64_t offset : {reg::kIdVersion, reg::kIdUnk08, reg::kIdCounts1, reg::kIdCounts2, reg::kIdUnk18, reg::kIdClusters}) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG13) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG14X) sgx.define(offset).read_only();
    for (uint64_t offset : {reg::kFaultInfo, reg::kFaultInfoG14X, reg::kFaultAddrG14X}) sgx.define(offset);
    const uint32_t cores = chip.max_num_cores, gps = chip.max_num_gps;
    if (c.layout.gpu == GpuLayout::G14X) {
      sgx.poke(reg::kIdVersion, (6u << 24) | (4u << 16) | (0x11u << 8));
      sgx.poke(reg::kIdCounts1, (uint32_t{chip.num_dies} << 16) | (uint32_t{chip.max_num_clusters} / chip.num_dies << 8) | cores);
      sgx.poke(reg::kIdCounts2, gps << 16);
      uint32_t words[3] = {};
      for (uint32_t bit = 0; bit < uint32_t{chip.max_num_clusters} * cores; ++bit) words[bit / 32] |= 1u << (bit % 32);
      for (uint32_t i = 0; i < 3; ++i) sgx.poke(reg::kCoreMaskG14X[i], words[i]);
    } else {
      const uint32_t generation = c.layout.gpu == GpuLayout::G13 ? 4 : 5;
      sgx.poke(reg::kIdVersion, (generation << 24) | (2u << 16) | (0x11u << 8));
      sgx.poke(reg::kIdClusters, uint32_t{chip.max_num_clusters} << 12);
      sgx.poke(reg::kIdCounts1, cores);
      sgx.poke(reg::kIdCounts2, gps << 16);
      sgx.poke(reg::kCoreMaskG13[0], (1u << cores) - 1);
    }
    if (!handoff.allocate(arena, 0x4000, 0x4000) || !ttbs.allocate(arena, AgxTtbs::kBytes, 0x4000) || !pagetables.allocate(arena, 0x8000, 0x4000)) abort();
    memcpy(handoff.view().data() + 0x8, &AgxHandoff::kMagic, 8);
    Tree tree(options_for(c.soc));
    const char* failure = nullptr;
    if (agx_read_power_config(tree.reader, tree.gpu, chip, &power, &failure) != Status::Ok) abort();
    firmware.translate = [this](uint64_t va, uint64_t bytes) { return translate(va, bytes); };
    firmware.handoff = handoff.view().data();
    asc.resolve = [this](uint64_t iova, uint64_t bytes) { return translate(sign_extend44(iova), bytes); };
    base_device = arena.live_device_allocations();
    base_heap = arena.live_heap_allocations();
  }
  uint8_t* translate(uint64_t va, uint64_t bytes) {
    if (bytes == 0 || !gpu.has_space()) return nullptr;
    const Optional<uint64_t> first = gpu.space().translate(va), last = gpu.space().translate(va + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return driver::dma_pointer(first.value());
  }
  bool start() {
    AgxGpuResources r;
    r.soc = combo.soc;
    r.layout = combo.layout;
    r.asc = &asc;
    r.sgx = &sgx;
    r.handoff = handoff.view();
    r.ttbs = ttbs.view();
    r.ttbs_bus = ttbs.bus();
    r.pagetables = pagetables.view();
    r.pagetables_bus = pagetables.bus();
    r.power = &power;
    r.listener = &device;
    const char* failure = nullptr;
    if (gpu.start(r, &failure) != Status::Ok) {
      printf("start failed at %s\n", failure ? failure : "?");
      return false;
    }
    return device.attach(power) == Status::Ok;
  }
  // The firmware finishes everything queued: each owned slot's stamp reaches its work queue's last value, then one Flag names them.
  void complete_all() {
    AgxEventMessage flag;
    flag.kind = AgxEventKind::Flag;
    for (uint32_t slot = 0; slot < event::kSlots; ++slot) {
      AgxWorkQueue* queue = device.router().queue_of(slot);
      if (!queue || queue->pending() == 0) continue;
      uint8_t* stamp = translate(gpu.event_slots().stamp_address(slot), 4);
      const uint32_t value = queue->last_value();
      if (stamp) __atomic_store_n(reinterpret_cast<uint32_t*>(stamp), value, __ATOMIC_RELEASE);
      flag.masks[slot / 32] |= 1u << (slot % 32);
    }
    device.event(flag);
  }
  uint32_t pending_submissions() {
    AgxFwView g = gpu.init_data().globals();
    return g.load32(fw::initdata::Globals::pending_submissions);
  }
  bool back_to_baseline() const {
    const bool same = arena.live_device_allocations() == base_device && arena.live_heap_allocations() == base_heap;
    if (!same) printf("live: device %llu (base %llu), heap %llu (base %llu)\n", (unsigned long long)arena.live_device_allocations(), (unsigned long long)base_device,
                      (unsigned long long)arena.live_heap_allocations(), (unsigned long long)base_heap);
    return same;
  }
};

// --- Argument blocks at the offsets of 17.2 to 17.4

std::vector<uint8_t> vm_create_block(uint64_t start, uint64_t end) {
  std::vector<uint8_t> b(24, 0);
  put<uint64_t>(b, 0, start);
  put<uint64_t>(b, 8, end);
  return b;
}
std::vector<uint8_t> id_block(uint32_t id) {
  std::vector<uint8_t> b(8, 0);
  put<uint32_t>(b, 0, id);
  return b;
}
std::vector<uint8_t> gem_create_block(uint64_t size, uint32_t flags, uint32_t vm_id) {
  std::vector<uint8_t> b(24, 0);
  put<uint64_t>(b, 0, size);
  put<uint32_t>(b, 8, flags);
  put<uint32_t>(b, 12, vm_id);
  return b;
}
std::vector<uint8_t> bind_op(uint32_t flags, uint32_t handle, uint64_t offset, uint64_t range, uint64_t addr, uint32_t stride = 32) {
  std::vector<uint8_t> b(stride > 32 ? stride : 32, 0);
  put<uint32_t>(b, 0, flags);
  put<uint32_t>(b, 4, handle);
  put<uint64_t>(b, 8, offset);
  put<uint64_t>(b, 16, range);
  put<uint64_t>(b, 24, addr);
  b.resize(stride);
  return b;
}
std::vector<uint8_t> vm_bind_block(uint32_t vm_id, uint32_t count, uint32_t stride, uint64_t userptr) {
  std::vector<uint8_t> b(24, 0);
  put<uint32_t>(b, 0, vm_id);
  put<uint32_t>(b, 4, count);
  put<uint32_t>(b, 8, stride);
  put<uint64_t>(b, 16, userptr);
  return b;
}
std::vector<uint8_t> bind_object_block(uint32_t op, uint32_t handle, uint64_t offset, uint64_t range, uint32_t object = 0) {
  std::vector<uint8_t> b(40, 0);
  put<uint32_t>(b, 0, op);
  put<uint32_t>(b, 4, uapi::kBindObjectTimestamps);
  put<uint32_t>(b, 8, handle);
  put<uint64_t>(b, 16, offset);
  put<uint64_t>(b, 24, range);
  put<uint32_t>(b, 32, object);
  return b;
}
std::vector<uint8_t> queue_create_block(uint32_t vm_id, uint32_t priority) {
  std::vector<uint8_t> b(24, 0);
  put<uint32_t>(b, 4, vm_id);
  put<uint32_t>(b, 8, priority);
  put<uint64_t>(b, 16, 0x1100000000ull);
  return b;
}
std::vector<uint8_t> submit_block(uint64_t syncs, uint64_t cmdbuf, uint32_t queue, uint32_t in, uint32_t out, uint32_t size) {
  std::vector<uint8_t> b(40, 0);
  put<uint64_t>(b, 0, syncs);
  put<uint64_t>(b, 8, cmdbuf);
  put<uint32_t>(b, 20, queue);
  put<uint32_t>(b, 24, in);
  put<uint32_t>(b, 28, out);
  put<uint32_t>(b, 32, size);
  return b;
}
std::vector<uint8_t> sync(uint32_t type, uint32_t handle, uint64_t point) {
  std::vector<uint8_t> b(16, 0);
  put<uint32_t>(b, 0, type);
  put<uint32_t>(b, 4, handle);
  put<uint64_t>(b, 8, point);
  return b;
}

void header(std::vector<uint8_t>& out, uint16_t type, uint16_t size, uint16_t vdm, uint16_t cdm) {
  const size_t at = out.size();
  out.resize(at + 8);
  put<uint16_t>(out, at, type);
  put<uint16_t>(out, at + 2, size);
  put<uint16_t>(out, at + 4, vdm);
  put<uint16_t>(out, at + 6, cdm);
}
// drm_asahi_cmd_compute (64 bytes): ts at 48 {start {handle, offset}, end {handle, offset}}.
void compute_command(std::vector<uint8_t>& out, uint16_t vdm, uint16_t cdm, uint32_t ts_handle = 0, uint32_t ts_offset = 0) {
  header(out, submit::kCompute, 64, vdm, cdm);
  const size_t at = out.size();
  out.resize(at + 64, 0);
  put<uint32_t>(out, at + 4, 3);                     // sampler_count
  put<uint64_t>(out, at + 8, 0x1500000000ull);       // cdm_ctrl_stream_base
  put<uint64_t>(out, at + 16, 0x1500001000ull);      // cdm_ctrl_stream_end
  put<uint64_t>(out, at + 24, 0x1800000000ull);      // sampler_heap
  put<uint32_t>(out, at + 48, ts_handle);
  put<uint32_t>(out, at + 52, ts_offset);
  put<uint32_t>(out, at + 56, ts_handle);
  put<uint32_t>(out, at + 60, ts_offset + 8);
}
// drm_asahi_cmd_render (240 bytes), a 1920x1080 single-sample pass with 32x32 tiles.
void render_command(std::vector<uint8_t>& out, uint16_t vdm, uint16_t cdm) {
  header(out, submit::kRender, 240, vdm, cdm);
  const size_t at = out.size();
  out.resize(at + 240, 0);
  put<uint32_t>(out, at + 0, tiling::kFlagProcessEmptyTiles | tiling::kFlagNoVertexClustering);
  put<uint32_t>(out, at + 4, 0x00770077);
  put<uint64_t>(out, at + 8, 0x1500000000ull);
  put<uint64_t>(out, at + 120, 0);
  put<uint64_t>(out, at + 136, 0x1800000000ull);
  put<uint16_t>(out, at + 148, 1920);
  put<uint16_t>(out, at + 150, 1080);
  put<uint16_t>(out, at + 152, 1);
  out[at + 156] = 32;
  out[at + 157] = 32;
  out[at + 158] = 1;
  out[at + 159] = 8;
  put<uint32_t>(out, at + 160, 0x3f800000);
  put<uint32_t>(out, at + 164, 0x3f800000);
}

struct Opened {
  Rig& rig;
  AgxFile file;
  explicit Opened(Rig& r) : rig(r), file(r.device) {}
  Status call(uint32_t number, std::vector<uint8_t>& block) { return file.ioctl(number, ByteView(block.data(), block.size()), rig.user); }
};

// --- The tests

void test_params_time_vm_gem(const Combo& combo) {
  Rig rig(combo);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    Opened f(rig);
    // GET_PARAMS: 592 bytes at the user pointer, or the prefix the size asks for.
    const uint64_t out = rig.user.add(std::vector<uint8_t>(600, 0xEE));
    std::vector<uint8_t> p(24, 0);
    put<uint64_t>(p, 8, out);
    put<uint64_t>(p, 16, 592);
    CHECK(f.call(uapi::kGetParams, p) == Status::Ok);
    const std::vector<uint8_t>& got = rig.user.regions[out];
    const GpuIdentity& id = rig.gpu.identity();
    CHECK(get<uint32_t>(got, 8) == id.generation && get<uint32_t>(got, 12) == uint32_t(uint8_t(id.variant)) && get<uint32_t>(got, 20) == chip_info(combo.soc).chip_id &&
          get<uint32_t>(got, 28) == id.clusters && get<uint32_t>(got, 32) == id.cores_per_cluster && get<uint64_t>(got, 40) == id.core_masks[0]);
    CHECK(get<uint64_t>(got, 0) == uapi::kFeatureSoftFaults && get<uint32_t>(got, 36) != 0 && get<uint64_t>(got, 560) == 0x7fffff8000ull && got[592] == 0xEE);
    const uint64_t small = rig.user.add(std::vector<uint8_t>(16, 0xEE));
    put<uint64_t>(p, 8, small);
    put<uint64_t>(p, 16, 12);
    CHECK(f.call(uapi::kGetParams, p) == Status::Ok && rig.user.regions[small][11] != 0xEE && rig.user.regions[small][12] == 0xEE);
    put<uint64_t>(p, 8, 0x5);   // not mapped
    CHECK(f.call(uapi::kGetParams, p) == Status::Fault);
    std::vector<uint8_t> wrong(20, 0);
    CHECK(f.call(uapi::kGetParams, wrong) == Status::Invalid);
    CHECK(f.call(0xC0086499u, wrong) == Status::Invalid);   // unknown number

    // GET_TIME: 24 MHz ticks to nanoseconds.
    rig.counter.value = 48000003;
    std::vector<uint8_t> t(16, 0);
    CHECK(f.call(uapi::kGetTime, t) == Status::Ok && get<uint64_t>(t, 8) == 2000000125ull);

    // VM_CREATE and VM_DESTROY.
    std::vector<uint8_t> v = vm_create_block(0x4000000000ull, 0x4020000000ull);
    CHECK(f.call(uapi::kVmCreate, v) == Status::Ok && get<uint32_t>(v, 16) == 1);
    std::vector<uint8_t> v2 = vm_create_block(0x4000000000ull, 0x4000004000ull);
    CHECK(f.call(uapi::kVmCreate, v2) == Status::Invalid);
    std::vector<uint8_t> d = id_block(9);
    CHECK(f.call(uapi::kVmDestroy, d) == Status::NotFound);

    // GEM_CREATE, MMAP_OFFSET, the mmap lookup, export.
    std::vector<uint8_t> g = gem_create_block(0x4001, uapi::kGemWriteback, 0);
    CHECK(f.call(uapi::kGemCreate, g) == Status::Ok && get<uint32_t>(g, 16) == 1);
    std::vector<uint8_t> gp = gem_create_block(0x8000, uapi::kGemVmPrivate, 1);
    CHECK(f.call(uapi::kGemCreate, gp) == Status::Ok && get<uint32_t>(gp, 16) == 2);
    std::vector<uint8_t> gbad = gem_create_block(0x8000, uapi::kGemVmPrivate, 7);
    CHECK(f.call(uapi::kGemCreate, gbad) == Status::NotFound);
    std::vector<uint8_t> m(16, 0);
    put<uint32_t>(m, 0, 1);
    CHECK(f.call(uapi::kGemMmapOffset, m) == Status::Ok && get<uint64_t>(m, 8) == (uint64_t{1} << 40));
    SharedPointer<AgxGemObject> object;
    uint64_t within = 0;
    CHECK(f.file.mmap_lookup((uint64_t{1} << 40) + 0x4000, &object, &within) == Status::Ok && within == 0x4000 && object->size() == 0x8000 && object->writeback());
    CHECK(f.file.mmap_lookup((uint64_t{1} << 40) + 0x8000, &object, &within) == Status::Invalid);
    CHECK(f.file.mmap_lookup(uint64_t{5} << 40, &object, &within) == Status::NotFound && !object);
    CHECK(f.file.mmap_lookup(uint64_t{1} << 40, &object, &within) == Status::Ok && object);
    put<uint32_t>(m, 0, 9);
    CHECK(f.call(uapi::kGemMmapOffset, m) == Status::NotFound);
    CHECK(f.file.export_check(1) == Status::Ok && f.file.export_check(2) == Status::Invalid && f.file.export_check(9) == Status::NotFound);

    // VM_BIND: two operations, the current 32-byte stride; the second maps one page repeatedly.
    std::vector<uint8_t> ops = bind_op(vm::kBindRead | vm::kBindWrite, 1, 0, 0x8000, 0x1000000000ull);
    const std::vector<uint8_t> single = bind_op(vm::kBindRead | vm::kBindSinglePage, 1, 0x4000, 0x10000, 0x1000100000ull);
    ops.insert(ops.end(), single.begin(), single.end());
    const uint64_t at = rig.user.add(ops);
    std::vector<uint8_t> b = vm_bind_block(1, 2, 32, at);
    CHECK(f.call(uapi::kVmBind, b) == Status::Ok);
    SharedPointer<AgxUserVm> vm = f.file.find_vm(1);
    CHECK(vm && vm->vm().translate(0x1000000000ull).has_value() && vm->vm().translate(0x1000004000ull).value() == object->pages()[1]);
    CHECK(vm->vm().translate(0x100010c000ull).has_value() && vm->vm().translate(0x100010c000ull).value() == object->pages()[1]);
    // An older 24-byte element (no `addr`: 0, below the window) is decoded and refused by the VM; a newer one with a nonzero tail too.
    const uint64_t old = rig.user.add(bind_op(vm::kBindRead, 1, 0, 0x4000, 0x1000000000ull, 24));
    b = vm_bind_block(1, 1, 24, old);
    CHECK(f.call(uapi::kVmBind, b) == Status::Invalid);
    std::vector<uint8_t> newer = bind_op(vm::kBindRead, 1, 0, 0x4000, 0x1000200000ull, 48);
    const uint64_t newer_zero = rig.user.add(newer);
    b = vm_bind_block(1, 1, 48, newer_zero);
    CHECK(f.call(uapi::kVmBind, b) == Status::Ok);
    newer[47] = 1;
    const uint64_t newer_bad = rig.user.add(newer);
    b = vm_bind_block(1, 1, 48, newer_bad);
    CHECK(f.call(uapi::kVmBind, b) == Status::Invalid);
    // Unknown handle, unknown VM, the VM's kernel range, past the object, a fault.
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindRead, 7, 0, 0x4000, 0x1000300000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::NotFound);
    b = vm_bind_block(5, 1, 32, at);
    CHECK(f.call(uapi::kVmBind, b) == Status::NotFound);
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindRead, 1, 0, 0x4000, 0x4000000000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Invalid);
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindRead, 1, 0x4000, 0x8000, 0x1000400000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Invalid);
    b = vm_bind_block(1, 3, 32, at);   // the third element is past the region
    CHECK(f.call(uapi::kVmBind, b) == Status::Fault);
    // A VM-private object of another VM.
    std::vector<uint8_t> v3 = vm_create_block(0x4000000000ull, 0x4020000000ull);
    CHECK(f.call(uapi::kVmCreate, v3) == Status::Ok && get<uint32_t>(v3, 16) == 2);
    b = vm_bind_block(2, 1, 32, rig.user.add(bind_op(vm::kBindRead, 2, 0, 0x4000, 0x1000000000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Invalid);
    // Unbind.
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindUnbind, 0, 0, 0x8000, 0x1000000000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Ok && !vm->vm().translate(0x1000000000ull).has_value());
    // GEM_CLOSE: the VM keeps the pages it maps.
    CHECK(f.file.gem_close(1) == Status::Ok && f.file.gem_close(1) == Status::NotFound && vm->vm().translate(0x100010c000ull).has_value());
    // The VM lets an object go once no page of it is mapped: still mapped at 0x1000100000 (16 pages) and 0x1000200000 (one page).
    CHECK(vm->kept_objects() == 1);
    // Cut a hole into the middle of the single-page range (two ranges remain), then take both parts and the other range away.
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindUnbind, 0, 0, 0x4000, 0x1000104000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Ok && vm->kept_objects() == 1 && vm->vm().translate(0x1000100000ull).has_value() &&
          !vm->vm().translate(0x1000104000ull).has_value() && vm->vm().translate(0x1000108000ull).has_value());
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindUnbind, 0, 0, 0x10000, 0x1000100000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Ok && vm->kept_objects() == 1);
    // A bind of another object over the last range replaces it: the closed object is freed.
    const uint64_t device_before = rig.arena.live_device_allocations();
    object = SharedPointer<AgxGemObject>();
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindRead, 2, 0, 0x4000, 0x1000200000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Ok && vm->kept_objects() == 1 && rig.arena.live_device_allocations() < device_before);
    b = vm_bind_block(1, 1, 32, rig.user.add(bind_op(vm::kBindUnbind, 0, 0, 0x4000, 0x1000200000ull)));
    CHECK(f.call(uapi::kVmBind, b) == Status::Ok && vm->kept_objects() == 0);
    d = id_block(2);
    CHECK(f.call(uapi::kVmDestroy, d) == Status::Ok && f.call(uapi::kVmDestroy, d) == Status::NotFound);
    vm = SharedPointer<AgxUserVm>();
    object = SharedPointer<AgxGemObject>();
  }
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

void test_submit(const Combo& combo) {
  Rig rig(combo);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  const char* name = combo.layout.gpu == GpuLayout::G14X ? "G14X" : combo.layout.gpu == GpuLayout::G14 ? "G14" : "G13";
  {
    Opened f(rig);
    std::vector<uint8_t> v = vm_create_block(0x4000000000ull, 0x4040000000ull);
    CHECK(f.call(uapi::kVmCreate, v) == Status::Ok);
    std::vector<uint8_t> g = gem_create_block(0x4000, 0, 0);
    CHECK(f.call(uapi::kGemCreate, g) == Status::Ok);
    // A timestamp object over the whole buffer.
    std::vector<uint8_t> o = bind_object_block(uapi::kBindObjectBind, 1, 0, 0x4000);
    CHECK(f.call(uapi::kGemBindObject, o) == Status::Ok && get<uint32_t>(o, 32) == 1);
    std::vector<uint8_t> obad = bind_object_block(uapi::kBindObjectBind, 1, 0, 0x8000);
    CHECK(f.call(uapi::kGemBindObject, obad) == Status::Invalid);
    obad = bind_object_block(uapi::kBindObjectBind, 4, 0, 0x4000);
    CHECK(f.call(uapi::kGemBindObject, obad) == Status::NotFound);
    uint64_t ts_va = 0;
    SharedPointer<AgxTimestampObject> keep;
    CHECK(f.file.timestamp(1, 0x10, &ts_va, &keep) == Status::Ok && ts_va >= fwspace::kTimestampBase && ts_va < fwspace::kTimestampEnd);
    CHECK(f.file.timestamp(1, 0x3ff9, &ts_va, &keep) == Status::Range && f.file.timestamp(2, 0, &ts_va, &keep) == Status::NotFound);
    keep = SharedPointer<AgxTimestampObject>();

    // Queues.
    std::vector<uint8_t> q = queue_create_block(1, uapi::kPriorityMedium);
    CHECK(f.call(uapi::kQueueCreate, q) == Status::Ok && get<uint32_t>(q, 12) == 1);
    std::vector<uint8_t> qbad = queue_create_block(1, uapi::kPriorityHigh);
    CHECK(f.call(uapi::kQueueCreate, qbad) == Status::Invalid);
    qbad = queue_create_block(3, uapi::kPriorityLow);
    CHECK(f.call(uapi::kQueueCreate, qbad) == Status::NotFound);
    SharedPointer<AgxUserQueue> queue = f.file.find_queue(1);
    CHECK(queue && queue->firmware_priority() == 2);

    // Sync objects: one to wait on (signalled), one binary and one timeline to signal.
    uint32_t in_sync = 0, out_binary = 0, out_timeline = 0;
    CHECK(f.file.sync_objects().create(true, &in_sync) == Status::Ok && f.file.sync_objects().create(false, &out_binary) == Status::Ok &&
          f.file.sync_objects().create(false, &out_timeline) == Status::Ok);
    std::vector<uint8_t> syncs = sync(uapi::kSyncBinary, in_sync, 0);
    const std::vector<uint8_t> s2 = sync(uapi::kSyncBinary, out_binary, 0), s3 = sync(uapi::kSyncTimeline, out_timeline, 5);
    syncs.insert(syncs.end(), s2.begin(), s2.end());
    syncs.insert(syncs.end(), s3.begin(), s3.end());
    const uint64_t syncs_at = rig.user.add(syncs);

    // A compute command (with timestamps) then a render that waits for it, as Mesa's OpenGL driver submits them (10.2).
    std::vector<uint8_t> cmdbuf;
    compute_command(cmdbuf, 0, 0, 1, 0x20);
    header(cmdbuf, submit::kSetFragmentAttachments, 24, submit::kNoBarrier, submit::kNoBarrier);
    cmdbuf.resize(cmdbuf.size() + 24, 0);
    put<uint64_t>(cmdbuf, cmdbuf.size() - 24, 0x1900000000ull);
    put<uint64_t>(cmdbuf, cmdbuf.size() - 16, 0x1000);
    render_command(cmdbuf, submit::kNoBarrier, 1);
    const uint64_t cmdbuf_at = rig.user.add(cmdbuf);
    const uint32_t kicks = rig.firmware.kicks();
    std::vector<uint8_t> s = submit_block(syncs_at, cmdbuf_at, 1, 1, 2, static_cast<uint32_t>(cmdbuf.size()));
    const Status submitted = f.call(uapi::kSubmit, s);
    if (submitted != Status::Ok) printf("%s: submit %s\n", name, status_name(submitted));
    CHECK(submitted == Status::Ok);
    CHECK(rig.firmware.kicks() == kicks + 1 && rig.pending_submissions() == 1 && rig.device.submits_in_flight() == 1);
    CHECK(queue->work_queue(wq::kPipeCompute).pending() == 1 && queue->work_queue(wq::kPipeVertex).pending() == 1 &&
          queue->work_queue(wq::kPipeFragment).pending() == 1);
    CHECK(queue->context().threshold() == 3 && queue->user_vm().vm().context() != 0);
    // 9.1.2: the VM is bound to its user context (TTB0 = its table | 1, the ASID in bits 63..48).
    const uint32_t context = queue->user_vm().vm().context();
    CHECK(rig.gpu.ttbs().ttb0(context) == (queue->user_vm().vm().root() | 1 | (uint64_t{context} << 48)) && rig.device.contexts().owner_id(context) == 1);
    List<AgxFenceRef> out(rig.arena);
    CHECK(f.file.sync_objects().wait_fences(out_binary, uapi::kSyncBinary, 0, out) == Status::Ok && out.count() == 1 && !out[0]->signalled());
    CHECK(f.file.sync_objects().wait_fences(out_timeline, uapi::kSyncTimeline, 5, out) == Status::Ok && out.count() == 2 && out[1].get() == out[0].get());
    // The firmware finishes: the fence signals Ok, the submit's memory goes back, pending_submissions returns to 0.
    rig.complete_all();
    CHECK(out[0]->signalled() && out[0]->error() == Status::Ok);
    rig.device.reap();
    CHECK(rig.device.submits_in_flight() == 0 && rig.pending_submissions() == 0 && queue->heap().in_flight() == 0);
    out.clear();

    // A second submit waits on the first's out-sync (signalled) and on timeline point 5; two waits on one timeline are refused.
    std::vector<uint8_t> waits = sync(uapi::kSyncTimeline, out_timeline, 5);
    const std::vector<uint8_t> w2 = sync(uapi::kSyncTimeline, out_timeline, 3);
    std::vector<uint8_t> twice = waits;
    twice.insert(twice.end(), w2.begin(), w2.end());
    std::vector<uint8_t> c2;
    compute_command(c2, submit::kNoBarrier, 0);
    const uint64_t c2_at = rig.user.add(c2);
    s = submit_block(rig.user.add(twice), c2_at, 1, 2, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Invalid);
    s = submit_block(rig.user.add(waits), c2_at, 1, 1, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Ok && rig.device.submits_in_flight() == 1);
    rig.complete_all();
    rig.device.reap();
    CHECK(rig.device.submits_in_flight() == 0);

    // Refusals before anything runs: unknown queue, empty or malformed command buffer, faults, unknown sync object, unknown timestamp
    // handle, a timestamp past its object, a waited point not submitted, a failed in-fence.
    s = submit_block(0, c2_at, 7, 0, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::NotFound);
    s = submit_block(0, c2_at, 1, 0, 0, 0);
    CHECK(f.call(uapi::kSubmit, s) == Status::Invalid);
    s = submit_block(0, c2_at, 1, 0, 0, 7);
    CHECK(f.call(uapi::kSubmit, s) == Status::Invalid);
    s = submit_block(0, 0x99, 1, 0, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Fault);
    s = submit_block(0x99, c2_at, 1, 1, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Fault);
    s = submit_block(rig.user.add(sync(uapi::kSyncBinary, 77, 0)), c2_at, 1, 1, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::NotFound);
    s = submit_block(rig.user.add(sync(uapi::kSyncTimeline, out_timeline, 9)), c2_at, 1, 1, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Invalid);
    std::vector<uint8_t> bad_ts;
    compute_command(bad_ts, 0, 0, 5, 0);
    s = submit_block(0, rig.user.add(bad_ts), 1, 0, 0, static_cast<uint32_t>(bad_ts.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::NotFound);
    bad_ts.clear();
    compute_command(bad_ts, 0, 0, 1, 0x3ff8);   // the end timestamp at 0x4000 is past the object
    s = submit_block(0, rig.user.add(bad_ts), 1, 0, 0, static_cast<uint32_t>(bad_ts.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Range);
    rig.device.reap();
    CHECK(rig.device.submits_in_flight() == 0 && rig.pending_submissions() == 0);
    uint32_t failed_sync = 0;
    CHECK(f.file.sync_objects().create(false, &failed_sync) == Status::Ok);
    CHECK(f.file.sync_objects().attach(failed_sync, uapi::kSyncBinary, 0, agx_signalled_fence(rig.arena, Status::Io)) == Status::Ok);
    s = submit_block(rig.user.add(sync(uapi::kSyncBinary, failed_sync, 0)), c2_at, 1, 1, 0, static_cast<uint32_t>(c2.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Canceled && rig.device.submits_in_flight() == 0);

    // QUEUE_DESTROY: the context is destroyed by the firmware (DestroyContext on device control) before the memory goes.
    const size_t control = rig.firmware.device_control().size();
    queue = SharedPointer<AgxUserQueue>();
    std::vector<uint8_t> qd = id_block(1);
    CHECK(f.call(uapi::kQueueDestroy, qd) == Status::Ok && f.call(uapi::kQueueDestroy, qd) == Status::NotFound);
    CHECK(rig.device.closing_queues() == 0 && rig.firmware.device_control().size() > control);
    std::vector<uint8_t> ou = bind_object_block(uapi::kBindObjectUnbind, 0, 0, 0, 1);
    CHECK(f.call(uapi::kGemBindObject, ou) == Status::Ok && f.call(uapi::kGemBindObject, ou) == Status::NotFound);
  }
  CHECK(rig.firmware.violations().empty());
  for (const std::string& v : rig.firmware.violations()) printf("%s: firmware: %s\n", name, v.c_str());
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

// 14.3: a crash fails the work in flight with ENODEV, and every later submit, queue and VM creation is refused.
void test_crash() {
  Rig rig(kCombos[2]);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    Opened f(rig);
    std::vector<uint8_t> v = vm_create_block(0x4000000000ull, 0x4040000000ull);
    std::vector<uint8_t> q = queue_create_block(1, uapi::kPriorityLow);
    CHECK(f.call(uapi::kVmCreate, v) == Status::Ok && f.call(uapi::kQueueCreate, q) == Status::Ok);
    uint32_t out_sync = 0;
    CHECK(f.file.sync_objects().create(false, &out_sync) == Status::Ok);
    std::vector<uint8_t> c;
    compute_command(c, 0, 0);
    render_command(c, 0, 1);
    std::vector<uint8_t> s = submit_block(rig.user.add(sync(uapi::kSyncBinary, out_sync, 0)), rig.user.add(c), 1, 0, 1, static_cast<uint32_t>(c.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Ok);
    List<AgxFenceRef> fences(rig.arena);
    CHECK(f.file.sync_objects().wait_fences(out_sync, uapi::kSyncBinary, 0, fences) == Status::Ok && !fences[0]->signalled());
    rig.device.crashed(ConstByteView());
    CHECK(fences[0]->signalled() && fences[0]->error() == Status::NoDevice && rig.logs.crashes == 1 && rig.device.refused());
    CHECK(f.call(uapi::kSubmit, s) == Status::NoDevice && f.call(uapi::kQueueCreate, q) == Status::NoDevice && f.call(uapi::kVmCreate, v) == Status::NoDevice);
    rig.device.reap();
    CHECK(rig.device.submits_in_flight() == 0);
  }
  rig.device.detach();
  (void)rig.gpu.stop();
  CHECK(rig.back_to_baseline());
}

// Closing a file with work in flight: the work keeps its queue and VM until it completes; detach then fails what is left.
void test_close_with_work() {
  Rig rig(kCombos[0]);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    Opened f(rig);
    std::vector<uint8_t> v = vm_create_block(0x4000000000ull, 0x4040000000ull);
    std::vector<uint8_t> q = queue_create_block(1, uapi::kPriorityLow);
    CHECK(f.call(uapi::kVmCreate, v) == Status::Ok && f.call(uapi::kQueueCreate, q) == Status::Ok);
    std::vector<uint8_t> c;
    for (int i = 0; i < 3; ++i) compute_command(c, submit::kNoBarrier, static_cast<uint16_t>(i));
    std::vector<uint8_t> s = submit_block(0, rig.user.add(c), 1, 0, 0, static_cast<uint32_t>(c.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::Ok);
  }
  CHECK(rig.device.submits_in_flight() == 1 && rig.device.closing_queues() == 1);
  rig.complete_all();
  rig.device.reap();
  CHECK(rig.device.submits_in_flight() == 0 && rig.device.closing_queues() == 0);
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

// Two processes submitting at once while the firmware (this thread) completes work: every fence signals Ok, nothing is left behind.
void test_threads() {
  Rig rig(kCombos[1]);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  constexpr int kSubmits = 40;
  {
    Opened a(rig), b(rig);
    Opened* files[2] = {&a, &b};
    std::vector<uint8_t> cmdbufs[2];
    uint64_t cmdbuf_at[2] = {};
    uint32_t out_sync[2] = {};
    for (int i = 0; i < 2; ++i) {
      std::vector<uint8_t> v = vm_create_block(0x4000000000ull, 0x4040000000ull);
      std::vector<uint8_t> q = queue_create_block(1, uapi::kPriorityLow);
      CHECK(files[i]->call(uapi::kVmCreate, v) == Status::Ok && files[i]->call(uapi::kQueueCreate, q) == Status::Ok);
      compute_command(cmdbufs[i], 0, 0);
      render_command(cmdbufs[i], 0, 1);
      cmdbuf_at[i] = rig.user.add(cmdbufs[i]);
      CHECK(files[i]->file.sync_objects().create(false, &out_sync[i]) == Status::Ok);
    }
    std::vector<std::vector<uint8_t>> points[2];
    for (int i = 0; i < 2; ++i) {
      for (int n = 1; n <= kSubmits; ++n) points[i].push_back(sync(uapi::kSyncTimeline, out_sync[i], static_cast<uint64_t>(n)));
    }
    // The user memory map is not changed once the threads run, so they only read it.
    std::vector<uint64_t> point_at[2];
    for (int i = 0; i < 2; ++i)
      for (auto& p : points[i]) point_at[i].push_back(rig.user.add(p));
    int done = 0, failures = 0;
    std::vector<std::thread> threads;
    for (int i = 0; i < 2; ++i) {
      threads.emplace_back([&, i] {
        for (int n = 0; n < kSubmits; ++n) {
          std::vector<uint8_t> s = submit_block(point_at[i][n], cmdbuf_at[i], 1, 0, 1, static_cast<uint32_t>(cmdbufs[i].size()));
          if (files[i]->call(uapi::kSubmit, s) != Status::Ok) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        }
        __atomic_add_fetch(&done, 1, __ATOMIC_RELEASE);
      });
    }
    while (__atomic_load_n(&done, __ATOMIC_ACQUIRE) != 2) {
      rig.complete_all();
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    for (std::thread& t : threads) t.join();
    rig.complete_all();
    rig.device.reap();
    CHECK(failures == 0 && rig.device.submits_in_flight() == 0 && rig.pending_submissions() == 0);
    for (int i = 0; i < 2; ++i) {
      List<AgxFenceRef> fences(rig.arena);
      CHECK(files[i]->file.sync_objects().wait_fences(out_sync[i], uapi::kSyncTimeline, kSubmits, fences) == Status::Ok);
      for (AgxFenceRef& fence : fences) CHECK(fence->signalled() && fence->error() == Status::Ok);
    }
  }
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

// 9.1.2, 10.10: 63 user contexts. With every one held by a VM with work in flight, the next VM's submit waits and gives up after the
// progress timeout; once the work completed, it takes the context of the VM idle longest (unbinding that one).
void test_contexts() {
  Rig rig(kCombos[0]);
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  {
    Opened f(rig);
    std::vector<uint8_t> c;
    compute_command(c, 0, 0);
    const uint64_t c_at = rig.user.add(c);
    for (uint32_t i = 1; i <= 64; ++i) {
      std::vector<uint8_t> v = vm_create_block(0x4000000000ull, 0x4020000000ull);
      std::vector<uint8_t> q = queue_create_block(i, uapi::kPriorityLow);
      CHECK(f.call(uapi::kVmCreate, v) == Status::Ok && f.call(uapi::kQueueCreate, q) == Status::Ok && get<uint32_t>(q, 12) == i);
    }
    for (uint32_t i = 1; i <= 63; ++i) {
      std::vector<uint8_t> s = submit_block(0, c_at, i, 0, 0, static_cast<uint32_t>(c.size()));
      CHECK(f.call(uapi::kSubmit, s) == Status::Ok);
    }
    std::vector<uint8_t> s = submit_block(0, c_at, 64, 0, 0, static_cast<uint32_t>(c.size()));
    CHECK(f.call(uapi::kSubmit, s) == Status::TimedOut);
    const uint32_t first_context = f.file.find_vm(1)->vm().context();
    CHECK(first_context != 0 && f.file.find_vm(64)->vm().context() == 0);
    rig.complete_all();
    rig.device.reap();
    CHECK(f.call(uapi::kSubmit, s) == Status::Ok);
    // The longest idle VM (the first) lost its context to VM 64.
    CHECK(f.file.find_vm(1)->vm().context() == 0 && f.file.find_vm(64)->vm().context() == first_context &&
          rig.device.contexts().owner_id(first_context) == 64);
    rig.complete_all();
    rig.device.reap();
    CHECK(rig.device.submits_in_flight() == 0);
  }
  rig.device.detach();
  CHECK(rig.gpu.stop() == Status::Ok);
  CHECK(rig.back_to_baseline());
}

}  // namespace

int main() {
  for (const Combo& combo : kCombos) {
    test_params_time_vm_gem(combo);
    test_submit(combo);
  }
  test_crash();
  test_close_with_work();
  test_threads();
  test_contexts();
  if (g_failed != 0) {
    printf("AgxDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxDeviceTest: all passed\n");
  return 0;
}
