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

// Host test of the parts of the A2xx GPU core added for runtime power and memory (docs/Hardware/Qualcomm/AdrenoA2xx.md 9, 15, 16) on the GPU model of
// tests/FakeAdrenoA2xxGpu.hpp, which models protected mode for registers below 0x200: runtime idle (power down after 66 ms, not while busy or before
// time, the full init on the next submit, a power-on failure and an init failure on the way up, suspend from idle), the housekeeping poll with the hang
// check, per-process page tables (the in-ring switch with protection off, the A20x VGT workaround draws reading the helper page through the new
// table, the A20x TLB flush on every submission, legacy microcode without protection, the switch back on release, refusals, allocation failure at
// every index) and the register dump taken at recovery.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA2xxGpu;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t B(uint32_t dword) { return uint64_t{dword} * 4; }
constexpr uint32_t pkt3(uint32_t opcode, uint32_t count) { return 0xC0000000u | (count - 1) << 16 | opcode << 8; }

std::vector<uint8_t> image(uint32_t dwords, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> bytes(dwords * 4u);
  for (uint32_t i = 1; i < dwords; ++i) {
    const uint32_t v = i == version_index ? version : 0xA000u + i;
    for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  return bytes;
}

struct FakePower final : IGpuPower {
  uint32_t ons = 0, offs = 0;
  bool refuse = false;
  bool on = true;
  bool power_on() override {
    ++ons;
    if (refuse) return false;
    on = true;
    return true;
  }
  void power_off() override {
    ++offs;
    on = false;
  }
};

struct Rig {
  DmaArena& arena;
  FakeAdrenoA2xxGpu gpu;
  FakeDriverTime time;
  std::vector<uint8_t> pm4, pfp;
  AdrenoA2xxFirmware firmware;
  AdrenoA2xxGpu core;
  FakePower power;
  explicit Rig(DmaArena& a, uint32_t pm4_version = 0x00220470u)
      : arena(a), pm4(image(1 + 3 * 8, 1, pm4_version)), pfp(image(1 + 10, 5, 0x00220471u)), firmware(a), core(gpu.model, time, a) {
    CHECK(firmware.adopt(ConstByteView(pm4.data(), pm4.size()), ConstByteView(pfp.data(), pfp.size())) == FirmwareError::None);
    core.set_power(&power);
  }
};

ChipIdentity chip(uint32_t dt_id) { return *identify_device_tree(dt_id); }

// A command buffer in GPU memory, mapped read-only into `space`.
struct Ib {
  driver::DmaBuffer memory;
  uint32_t address = 0;
  uint32_t dwords = 0;
  AdrenoA2xxAddressSpace* space = nullptr;
  bool make(DmaArena& arena, AdrenoA2xxAddressSpace& in, const std::vector<uint32_t>& words) {
    if (!memory.allocate(arena, words.size() * 4, 4096, driver::DmaZone::Below4G)) return false;
    for (size_t i = 0; i < words.size(); ++i)
      for (uint32_t k = 0; k < 4; ++k) memory.view()[i * 4 + k] = static_cast<uint8_t>(words[i] >> (8 * k));
    dwords = static_cast<uint32_t>(words.size());
    space = &in;
    return in.map(memory.bus(), words.size() * 4, Access::Read, &address) == MapStatus::Done;
  }
  CommandBuffer buffer() const { return CommandBuffer{address, dwords, BufferKind::Buffer}; }
  void release() {
    if (address) (void)space->unmap(address);
    address = 0;
    memory.release();
  }
};

std::vector<FakeAdrenoA2xxGpu::Packet> ring_packets(const FakeAdrenoA2xxGpu& gpu) {
  std::vector<FakeAdrenoA2xxGpu::Packet> out;
  for (const auto& p : gpu.packets)
    if (!p.in_ib) out.push_back(p);
  return out;
}

bool is3(const FakeAdrenoA2xxGpu::Packet& p, uint32_t opcode, const std::vector<uint32_t>& payload) {
  return p.type == 3 && p.opcode == opcode && p.payload == payload;
}
bool is0(const FakeAdrenoA2xxGpu::Packet& p, uint32_t reg, const std::vector<uint32_t>& payload) {
  return p.type == 0 && p.opcode == reg && p.payload == payload;
}

// --- Runtime idle ---

void test_runtime_idle(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  Ib ib;
  CHECK(ib.make(arena, rig.core.address_space(), {pkt3(0x10, 1), 0x11111111u}));
  const CommandBuffer job[] = {ib.buffer()};
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  // Not before 66 ms.
  rig.time.advance(60'000);
  rig.core.poll();
  CHECK(!rig.core.idle_off());
  // Busy: stays up even after the delay.
  rig.gpu.busy = true;
  rig.time.advance(10'000);
  rig.core.poll();
  CHECK(!rig.core.idle_off());
  rig.gpu.busy = false;
  rig.core.poll();
  CHECK(rig.core.idle_off());
  CHECK_EQ(rig.core.idle_power_downs(), 1);
  CHECK_EQ(rig.power.offs, 1);
  CHECK_EQ(rig.gpu.value_of(reg::kCpMeCntl), 0x10000000u);
  CHECK_EQ(rig.gpu.value_of(reg::kCpIntCntl), 0);
  CHECK_EQ(rig.gpu.value_of(reg::kMhInterruptMask), 0);
  // Without clocks nothing touches the registers: a map does not invalidate by MMIO, the fast routine reads nothing, poll does nothing.
  rig.gpu.model.clear_log();
  Ib other;
  CHECK(other.make(arena, rig.core.address_space(), {pkt3(0x10, 1), 0x22222222u}));
  rig.gpu.raise_rbbm(1);
  CHECK(!rig.core.handle_interrupt());
  rig.time.advance(300'000);
  rig.core.poll();
  CHECK(rig.gpu.model.accesses().empty());
  rig.gpu.model.poke(B(reg::kRbbmIntStatus), 0);
  // The next submit powers up and runs the full init (reset, upload, CP_ME_INIT) before the job.
  const uint64_t resets = rig.gpu.resets.size();
  const CommandBuffer job2[] = {other.buffer()};
  CHECK(rig.core.submit(job2, false, &f) == GpuError::None);
  CHECK_EQ(rig.power.ons, 1);
  CHECK(!rig.core.idle_off());
  CHECK_EQ(rig.gpu.resets.size(), resets + 1);
  CHECK_EQ(rig.gpu.value_of(reg::kMhMmuInvalidate), 3);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  CHECK_EQ(f, 2);   // the fence numbering continues across the power cycle
  bool ran = false;
  for (const auto& p : rig.gpu.packets) ran |= p.in_ib && p.payload == std::vector<uint32_t>{0x22222222u};
  CHECK(ran);
  // Idle again, then the clocks refuse: submit says so and the GPU stays idle (the next submit tries again).
  rig.time.advance(70'000);
  rig.core.poll();
  CHECK(rig.core.idle_off());
  rig.power.refuse = true;
  CHECK(rig.core.submit(job, false, &f) == GpuError::Power);
  CHECK(rig.core.idle_off());
  CHECK_EQ(rig.core.timeline().last_created(), 2);
  rig.power.refuse = false;
  // Suspend from idle touches nothing; resume runs the init.
  rig.gpu.model.clear_log();
  CHECK(rig.core.suspend() == GpuError::None);
  CHECK(rig.core.suspended());
  CHECK(rig.gpu.model.accesses().empty());
  CHECK(rig.core.resume() == GpuError::None);
  CHECK(!rig.core.suspended() && !rig.core.idle_off());
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  // An init that fails on the way up loses the GPU and gives the clocks back.
  rig.time.advance(70'000);
  rig.core.poll();
  CHECK(rig.core.idle_off());
  const uint32_t offs = rig.power.offs;
  rig.gpu.consume = false;
  CHECK(rig.core.submit(job, false, &f) == GpuError::RingNotDrained);
  CHECK_EQ(rig.power.offs, offs + 1);
  CHECK(rig.core.submit(job, false, &f) == GpuError::NotReady);
  ib.release();
  other.release();
  rig.core.shutdown();
}

void test_poll_hang_check(DmaArena& arena) {
  // poll() alone (the housekeeping thread's call) finds the hang and recovers, with no one waiting.
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  Ib hang;
  CHECK(hang.make(arena, rig.core.address_space(), {pkt3(0x10, 1), FakeAdrenoA2xxGpu::kHangMarker}));
  const CommandBuffer job[] = {hang.buffer()};
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  for (uint32_t i = 0; i < 20 && rig.core.recoveries() == 0; ++i) {
    rig.time.advance(kHangCheckPeriodUs);
    rig.core.poll();
  }
  CHECK_EQ(rig.core.recoveries(), 1);
  CHECK(rig.core.timeline().wait(f, 0) == driver::FenceStatus::Failed);
  // Nothing outstanding and idle: the same poll powers it down later.
  rig.time.advance(kAutosuspendUs);
  rig.core.poll();
  CHECK(rig.core.idle_off());
  hang.release();
}

// --- Page tables ---

void test_table_switch(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  const uint32_t shared = rig.core.address_space().table().base();
  CHECK_EQ(rig.core.current_table(), shared);
  UniquePointer<AdrenoA2xxAddressSpace> space;
  CHECK(rig.core.create_space(space) == GpuError::None);
  CHECK(space && space->ready());
  // The globals at the shared addresses.
  CHECK(space->translate(rig.core.ring_gpu_address()).has_value());
  CHECK(space->translate(rig.core.fence_gpu_address()).has_value());
  CHECK(space->translate(rig.core.helper_gpu_address()).has_value());
  Ib ib;
  CHECK(ib.make(arena, *space, {pkt3(0x10, 1), 0x44444444u}));
  // Not mapped in the shared table: only the switch makes it reachable.
  CHECK(!rig.core.address_space().translate(ib.address).has_value());
  const CommandBuffer job[] = {ib.buffer()};
  rig.gpu.packets.clear();
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  const uint32_t table = space->table().base();
  auto ring = ring_packets(rig.gpu);
  CHECK(ring.size() >= 7);
  if (ring.size() >= 7) {
    CHECK(is3(ring[0], 0x5f, {0}));
    CHECK(is3(ring[1], 0x26, {0}));
    CHECK(is0(ring[2], reg::kMhMmuPtBase, {table}));
    CHECK(is0(ring[3], reg::kMhMmuInvalidate, {3}));
    CHECK(is3(ring[4], 0x3b, {0x7FFF}));
    CHECK(is3(ring[5], 0x5f, {1}));
    CHECK(is3(ring[6], 0x37, {ib.address, 2}));
  }
  CHECK_EQ(rig.gpu.protection_faults, 0);
  CHECK_EQ(rig.gpu.value_of(reg::kMhMmuPtBase), table);
  CHECK_EQ(rig.core.current_table(), table);
  CHECK_EQ(rig.core.table_switches(), 1);
  bool ran = false;
  for (const auto& p : rig.gpu.packets) ran |= p.in_ib && p.payload == std::vector<uint32_t>{0x44444444u};
  CHECK(ran);
  // The same space again: no switch; the A22x has no per-submission flush.
  rig.gpu.packets.clear();
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  ring = ring_packets(rig.gpu);
  CHECK(!ring.empty() && is3(ring[0], 0x37, {ib.address, 2}));
  CHECK_EQ(rig.core.table_switches(), 1);
  // A job in the shared table switches back.
  Ib shared_ib;
  CHECK(shared_ib.make(arena, rig.core.address_space(), {pkt3(0x10, 1), 0x55555555u}));
  const CommandBuffer shared_job[] = {shared_ib.buffer()};
  CHECK(rig.core.submit(shared_job, false, &f) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  CHECK_EQ(rig.core.current_table(), shared);
  CHECK_EQ(rig.gpu.value_of(reg::kMhMmuPtBase), shared);
  CHECK_EQ(rig.core.table_switches(), 2);
  // Back into the space, then release it: the CP still points at it, so it is switched back by MMIO with the GPU idle.
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  rig.gpu.model.clear_log();
  CHECK(rig.core.release_space(*space, 1'000'000) == GpuError::None);
  CHECK(rig.gpu.model.wrote_exactly({{B(reg::kMhMmuPtBase), shared}, {B(reg::kMhMmuInvalidate), 3}}));
  CHECK_EQ(rig.core.current_table(), shared);
  // A pending job keeps it in use: the release times out.
  rig.gpu.consume = false;
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.release_space(*space, 100'000) == GpuError::Busy);
  rig.gpu.consume = true;
  CHECK(rig.core.wait(f, 5'000'000) != driver::FenceStatus::TimedOut);
  CHECK(rig.core.release_space(*space, 1'000'000) == GpuError::None);
  // The shared space itself is not released this way.
  CHECK(rig.core.release_space(rig.core.address_space(), 0) == GpuError::BadSpace);
  ib.release();
  shared_ib.release();
  space = UniquePointer<AdrenoA2xxAddressSpace>();
  rig.core.shutdown();
}

void test_table_switch_a20x(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02000000u), rig.firmware) == GpuError::None);
  UniquePointer<AdrenoA2xxAddressSpace> space;
  CHECK(rig.core.create_space(space) == GpuError::None);
  Ib ib;
  CHECK(ib.make(arena, *space, {pkt3(0x10, 1), 0x66666666u}));
  const CommandBuffer job[] = {ib.buffer()};
  rig.gpu.packets.clear();
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  const uint32_t table = space->table().base(), helper = rig.core.helper_gpu_address();
  auto ring = ring_packets(rig.gpu);
  CHECK(ring.size() >= 12);
  if (ring.size() >= 12) {
    CHECK(is3(ring[0], 0x5f, {0}));
    CHECK(is3(ring[1], 0x26, {0}));
    CHECK(is0(ring[2], reg::kMhMmuPtBase, {table}));
    CHECK(is0(ring[3], reg::kMhMmuInvalidate, {3}));
    CHECK(is3(ring[4], 0x2d, {0x00040000u | (reg::kPaSuScModeCntl - 0x2000), 0}));
    CHECK(is3(ring[5], 0x4b, {helper}));
    CHECK(is3(ring[6], 0x34, {0, 0x0003C004u, 0, 3, helper, 6}));
    CHECK(is3(ring[7], 0x34, {0, 0x0003C004u, 0, 3, helper, 6}));
    CHECK(is3(ring[8], 0x26, {0}));
    CHECK(is3(ring[9], 0x3b, {0x7FFF}));
    CHECK(is3(ring[10], 0x5f, {1}));
    CHECK(is3(ring[11], 0x37, {ib.address, 2}));
  }
  // The dummy draws read the helper's indices through the new table.
  CHECK_EQ(rig.gpu.bin_draws, 2);
  CHECK_EQ(rig.gpu.bin_draw_faults, 0);
  CHECK_EQ(rig.gpu.protection_faults, 0);
  // The same space again: no switch, but the A20x TLB flush from the ring.
  rig.gpu.packets.clear();
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  ring = ring_packets(rig.gpu);
  CHECK(ring.size() >= 6);
  if (ring.size() >= 6) {
    CHECK(is3(ring[0], 0x5f, {0}));
    CHECK(is3(ring[1], 0x26, {0}));
    CHECK(is0(ring[2], reg::kMhMmuInvalidate, {3}));
    CHECK(is3(ring[3], 0x3b, {0x7FFF}));
    CHECK(is3(ring[4], 0x5f, {1}));
    CHECK(is3(ring[5], 0x37, {ib.address, 2}));
  }
  CHECK_EQ(rig.gpu.bin_draws, 2);
  CHECK_EQ(rig.gpu.protection_faults, 0);
  // Recovery puts the shared table back (the init writes MH_MMU_PT_BASE); the next job in the space switches again.
  Ib hang;
  CHECK(hang.make(arena, *space, {pkt3(0x10, 1), FakeAdrenoA2xxGpu::kHangMarker}));
  const CommandBuffer hang_job[] = {hang.buffer()};
  CHECK(rig.core.submit(hang_job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 5'000'000) == driver::FenceStatus::Failed);
  CHECK_EQ(rig.core.recoveries(), 1);
  CHECK_EQ(rig.core.current_table(), rig.core.address_space().table().base());
  const uint32_t switches = rig.core.table_switches();
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  CHECK_EQ(rig.core.table_switches(), switches + 1);
  CHECK(rig.core.release_space(*space, 1'000'000) == GpuError::None);
  ib.release();
  hang.release();
  space = UniquePointer<AdrenoA2xxAddressSpace>();
}

void test_table_switch_legacy(DmaArena& arena) {
  // Legacy microcode: no protected mode to turn off, the rest the same.
  Rig rig(arena, 0);
  CHECK(rig.core.initialize(chip(0x02000000u), rig.firmware) == GpuError::None);
  UniquePointer<AdrenoA2xxAddressSpace> space;
  CHECK(rig.core.create_space(space) == GpuError::None);
  Ib ib;
  CHECK(ib.make(arena, *space, {pkt3(0x10, 1), 0x77777777u}));
  const CommandBuffer job[] = {ib.buffer()};
  rig.gpu.packets.clear();
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f, space.get()) == GpuError::None);
  CHECK(rig.core.wait(f, 1'000'000) == driver::FenceStatus::Done);
  const auto ring = ring_packets(rig.gpu);
  CHECK(ring.size() >= 3 && is3(ring[0], 0x26, {0}) && is0(ring[1], reg::kMhMmuPtBase, {space->table().base()}));
  for (const auto& p : ring) CHECK(!(p.type == 3 && p.opcode == 0x5f));
  ib.release();
  CHECK(rig.core.release_space(*space, 1'000'000) == GpuError::None);
}

void test_space_refusals(DmaArena& arena) {
  Rig rig(arena), other(arena);
  CHECK(rig.core.initialize(chip(0x02020000u), rig.firmware) == GpuError::None);
  CHECK(other.core.initialize(chip(0x02020000u), other.firmware) == GpuError::None);
  UniquePointer<AdrenoA2xxAddressSpace> foreign;
  CHECK(other.core.create_space(foreign) == GpuError::None);
  const CommandBuffer job[] = {{0x01000000u, 4, BufferKind::Buffer}};
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f, foreign.get()) == GpuError::BadSpace);   // another GPU's ring
  AdrenoA2xxAddressSpace unready;
  CHECK(rig.core.submit(job, false, &f, &unready) == GpuError::BadSpace);
  CHECK_EQ(rig.core.timeline().last_created(), 0);
  // Not before init.
  AdrenoA2xxGpu off(rig.gpu.model, rig.time, arena);
  UniquePointer<AdrenoA2xxAddressSpace> none;
  CHECK(off.create_space(none) == GpuError::NotReady);
  CHECK(!none);
  // map_at refuses what is taken or misaligned.
  UniquePointer<AdrenoA2xxAddressSpace> space;
  CHECK(rig.core.create_space(space) == GpuError::None);
  CHECK(space->map_at(rig.core.ring_gpu_address(), 0x10000000u, 4096, Access::Read) == MapStatus::AlreadyMapped);
  CHECK(space->map_at(0x01000800u, 0x10000000u, 4096, Access::Read) == MapStatus::BadRange);
  CHECK(space->map_at(0x00F00000u, 0x10000000u, 4096, Access::Read) == MapStatus::BadRange);
  // Memory running out at every allocation of create_space(): refused, nothing left behind.
  const uint64_t heap = arena.live_heap_allocations(), device = arena.live_device_allocations();
  for (uint32_t n = 0;; ++n) {
    arena.fail_after(n);
    UniquePointer<AdrenoA2xxAddressSpace> attempt;
    const GpuError error = rig.core.create_space(attempt);
    arena.clear_failures();
    if (error == GpuError::None) {
      CHECK(attempt && attempt->ready());
      break;
    }
    CHECK(error == GpuError::OutOfMemory);
    CHECK(!attempt);
    CHECK_EQ(arena.live_heap_allocations(), heap);
    CHECK_EQ(arena.live_device_allocations(), device);
    if (n > 20) {
      CHECK(false);
      break;
    }
  }
  CHECK_EQ(arena.live_heap_allocations(), heap);
  CHECK_EQ(arena.live_device_allocations(), device);
}

// --- The register dump at recovery ---

void test_snapshot_at_recovery(DmaArena& arena) {
  Rig rig(arena);
  CHECK(rig.core.initialize(chip(0x02020506u), rig.firmware) == GpuError::None);
  AdrenoA2xxSnapshot snapshot(arena);
  CHECK(!rig.core.copy_last_snapshot(snapshot));   // none yet
  rig.gpu.model.poke(B(reg::kCpScratchReg5), 0x5555);
  Ib hang;
  CHECK(hang.make(arena, rig.core.address_space(), {pkt3(0x10, 1), FakeAdrenoA2xxGpu::kHangMarker}));
  const CommandBuffer job[] = {hang.buffer()};
  uint64_t f = 0;
  CHECK(rig.core.submit(job, false, &f) == GpuError::None);
  CHECK(rig.core.wait(f, 5'000'000) == driver::FenceStatus::Failed);
  CHECK(rig.core.copy_last_snapshot(snapshot));
  CHECK(snapshot.complete());
  uint32_t value = 0;
  CHECK(snapshot.register_value(reg::kCpScratchReg5, &value) && value == 0x5555);
  CHECK(snapshot.register_value(reg::kCpIb1Base, &value) && value == hang.address);   // taken before the reset
  CHECK_EQ(snapshot.section(SnapshotSection::InstructionStore).size(), 1536 * 3);   // hung: the A225 store
  CHECK_EQ(snapshot.section(SnapshotSection::MiuDebug).size(), 16);                 // A22x
  CHECK(snapshot.section(SnapshotSection::PaSuDebug).empty());
  hang.release();
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_runtime_idle(arena);
  test_poll_hang_check(arena);
  test_table_switch(arena);
  test_table_switch_a20x(arena);
  test_table_switch_legacy(arena);
  test_space_refusals(arena);
  test_snapshot_at_recovery(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA2xxGpuPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxGpuPowerTest: all passed\n");
  return 0;
}
