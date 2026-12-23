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

// Host test of the SDMA 7.0 kernel rings of docs/Hardware/AMD/Navi4x.md (7.5, 10.1, 10.6, 10.7): queue 0 programming of both engines
// step by step against the register model (engine 1 at +0x600 / +0x20, the NBIF range only from engine 0, a restored write pointer,
// every refused configuration), the stop, idle test and soft reset, and the kernel ring in GART-mapped system memory driven by a fake
// SDMA engine that executes NOP, WRITE, INDIRECT and FENCE packets when its doorbell is written: the ring test, the indirect-buffer
// test, wrap-around, a full ring, an engine that never runs, allocation failures, and several threads submitting at once; the 15.4 queue
// reset (inside RLC safe mode, the request polled until it clears) and the recovery of the kernel ring from its saved pointers.
#include <stdio.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdmaPackets.hpp"

using namespace hardware::amd_navi4x;
namespace amd_core = hardware::amd_core;
using drivertest::DmaArena;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVram;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;

SdmaQueueConfig config() {
  SdmaQueueConfig c;
  c.ring_address = 0x0000123456789A00ull;
  c.ring_dwords = 1024;
  c.rptr_report_address = 0x0000000100002000ull;
  c.wptr_shadow_address = 0x0000000100002008ull;
  c.doorbell_index = doorbell::kSdmaEngine[1];
  c.hang_timeout_ms = 2000;
  return c;
}

void test_queue_start() {
  for (uint32_t engine = 0; engine < kSdmaEngines; ++engine) {
    FakeNavi4xGpu gpu;
    auto at = [&](reg::Reg r) { return gpu.at(sdma_reg(r, engine)); };
    const uint64_t cntl = at(reg::kSdma0Queue0RbCntl);
    gpu.regs.poke(cntl, reg::kSdma0Queue0RbCntl_WptrPollEnable.mask() | reg::kSdma0Queue0RbCntl_RbEnable.mask() | (1u << 30));
    gpu.regs.poke(at(reg::kSdma0Utcl1Page), 0xFFFFFFFFu);
    gpu.regs.poke(at(reg::kSdma0McuCntl), 3u | (5u << 2));
    gpu.regs.poke(at(reg::kSdma0WatchdogCntl), 0x1200);
    SdmaQueueConfig c = config();
    c.doorbell_index = doorbell::kSdmaEngine[engine];
    CHECK(sdma_queue_start(gpu.mmio, engine, c) == SdmaStatus::kOk);
    // Step 1 keeps the other bits (the register poll bit too), step 4 turns that off and the write-back and MCU poll on.
    const uint32_t base_cntl = (1u << 30) | reg::kSdma0Queue0RbCntl_WptrPollEnable.mask() | reg::kSdma0Queue0RbCntl_RbSize.place(10) |
                               reg::kSdma0Queue0RbCntl_RbPriv.mask();
    const uint32_t full_cntl = (base_cntl & ~reg::kSdma0Queue0RbCntl_WptrPollEnable.mask()) |
                               reg::kSdma0Queue0RbCntl_RptrWritebackEnable.mask() | reg::kSdma0Queue0RbCntl_McuWptrPollEnable.mask();
    const uint32_t dword = doorbell::dword_index(doorbell::kSdmaEngine[engine]);
    CHECK(gpu.regs.wrote_in_order({{cntl, base_cntl},
                                   {at(reg::kSdma0Queue0RbRptr), 0}, {at(reg::kSdma0Queue0RbRptrHi), 0},
                                   {at(reg::kSdma0Queue0RbWptr), 0}, {at(reg::kSdma0Queue0RbWptrHi), 0},
                                   {at(reg::kSdma0Queue0RbWptrPollAddrLo), 0x00002008}, {at(reg::kSdma0Queue0RbWptrPollAddrHi), 1},
                                   {at(reg::kSdma0Queue0RbRptrAddrHi), 1}, {at(reg::kSdma0Queue0RbRptrAddrLo), 0x00002000},
                                   {cntl, full_cntl},
                                   {at(reg::kSdma0Queue0RbBase), 0x3456789A}, {at(reg::kSdma0Queue0RbBaseHi), 0x12},
                                   {at(reg::kSdma0Queue0MinorPtrUpdate), 1},
                                   {at(reg::kSdma0Queue0RbWptr), 0}, {at(reg::kSdma0Queue0RbWptrHi), 0},
                                   {at(reg::kSdma0Queue0Doorbell), 1u << 28},
                                   {at(reg::kSdma0Queue0DoorbellOffset), dword << 2},
                                   {at(reg::kSdma0Queue0MinorPtrUpdate), 0},
                                   {at(reg::kSdma0WatchdogCntl), 0x1200 | 20},
                                   {at(reg::kSdma0Utcl1Cntl), (3u << 9) | 9u},
                                   {at(reg::kSdma0Utcl1Page), (0x00FF0FFFu) | (2u << 12) | (3u << 14)},
                                   {at(reg::kSdma0McuCntl), 5u << 2},
                                   {cntl, full_cntl | 1u},
                                   {at(reg::kSdma0Queue0IbCntl), 1u}}));
    // The NBIF SDMA range is programmed once, from engine 0: offset 0x200 dwords, 40 dwords for two engines, AWID 0xE, AWADDR 3.
    const std::vector<uint64_t> s2a = gpu.regs.writes_to(gpu.at(s2a_register(S2aEntry::kSdma)));
    if (engine == 0) {
      CHECK(s2a.size() == 1 && s2a[0] == s2a_value(0, 0xE, 0x200, 40, 3));
    } else {
      CHECK(s2a.empty());
      CHECK(gpu.regs.writes_to(gpu.at(reg::kSdma0Queue0RbCntl)).empty());   // engine 0 untouched
    }
  }
  // A restored write pointer goes to all four pointer registers in bytes.
  {
    FakeNavi4xGpu gpu;
    SdmaQueueConfig c = config();
    c.wptr_dwords = 0x40000001ull;
    CHECK(sdma_queue_start(gpu.mmio, 0, c) == SdmaStatus::kOk);
    CHECK(gpu.regs.writes_to(gpu.at(reg::kSdma0Queue0RbRptr)) == std::vector<uint64_t>({4}));
    CHECK(gpu.regs.writes_to(gpu.at(reg::kSdma0Queue0RbRptrHi)) == std::vector<uint64_t>({1}));
    CHECK(gpu.regs.writes_to(gpu.at(reg::kSdma0Queue0RbWptr)) == std::vector<uint64_t>({4, 4}));
    CHECK(gpu.regs.writes_to(gpu.at(reg::kSdma0Queue0RbWptrHi)) == std::vector<uint64_t>({1, 1}));
  }
  // Refusals write nothing.
  auto refused = [](SdmaQueueConfig c, uint32_t engine = 0) {
    FakeNavi4xGpu gpu;
    return sdma_queue_start(gpu.mmio, engine, c) == SdmaStatus::kBadConfig && gpu.regs.write_count() == 0;
  };
  SdmaQueueConfig c = config();
  CHECK(refused(c, 2));
  c.ring_dwords = 1000;
  CHECK(refused(c));
  c.ring_dwords = 128;
  CHECK(refused(c));
  c.ring_dwords = 1u << 17;
  CHECK(refused(c));
  c = config();
  c.ring_address |= 0x80;
  CHECK(refused(c));
  c = config();
  c.rptr_report_address |= 2;
  CHECK(refused(c));
  c = config();
  c.wptr_shadow_address |= 1;
  CHECK(refused(c));
  c = config();
  c.wptr_dwords = 1ull << 62;
  CHECK(refused(c));
  c = config();
  c.doorbell_index = doorbell::kLast + 1;
  CHECK(refused(c));
}

void test_hang_count() {
  CHECK(sdma_hang_count(0) == 1 && sdma_hang_count(99) == 1 && sdma_hang_count(100) == 1 && sdma_hang_count(250) == 2);
  CHECK(sdma_hang_count(10'000) == 100 && sdma_hang_count(25'500) == 255 && sdma_hang_count(1'000'000) == 255);
}

void test_stop_idle_reset() {
  FakeNavi4xGpu gpu;
  for (uint32_t e = 0; e < kSdmaEngines; ++e) {
    gpu.regs.poke(gpu.at(sdma_reg(reg::kSdma0Queue0RbCntl, e)), 0x00801015u);
    gpu.regs.poke(gpu.at(sdma_reg(reg::kSdma0Queue0IbCntl, e)), 0x11u);
  }
  sdma_stop(gpu.mmio);
  for (uint32_t e = 0; e < kSdmaEngines; ++e) {
    CHECK(gpu.regs.peek(gpu.at(sdma_reg(reg::kSdma0Queue0RbCntl, e))) == 0x00801014u);
    CHECK(gpu.regs.peek(gpu.at(sdma_reg(reg::kSdma0Queue0IbCntl, e))) == 0x10u);
    CHECK((gpu.regs.peek(gpu.at(sdma_reg(reg::kSdma0McuCntl, e))) & 1u) == 1u);
  }
  // The queues stop before either engine halts.
  CHECK(gpu.regs.wrote_in_order({{gpu.at(sdma_reg(reg::kSdma0Queue0IbCntl, 1)), 0x10u}, {gpu.at(reg::kSdma0McuCntl), 1u}}));

  CHECK(!sdma_idle(gpu.mmio));
  gpu.regs.poke(gpu.at(reg::kSdma0StatusReg), 1);
  CHECK(!sdma_idle(gpu.mmio));
  gpu.regs.poke(gpu.at(reg::kSdma1StatusReg), 1);
  CHECK(sdma_idle(gpu.mmio));

  gpu.regs.clear_log();
  const uint64_t t0 = gpu.time.now_us();
  sdma_soft_reset(gpu.mmio, 1);
  const uint64_t grbm = gpu.at(reg::kGrbmSoftReset);
  CHECK(gpu.regs.wrote_in_order({{gpu.at(sdma_reg(reg::kSdma0McuCntl, 1)), 3u},
                                 {gpu.at(sdma_reg(reg::kSdma0Queue0Preempt, 1)), 0},
                                 {grbm, 1u << 24},
                                 {grbm, 0}}));
  CHECK(gpu.regs.read_count(grbm) == 2 && gpu.time.now_us() - t0 >= 300);
  gpu.regs.clear_log();
  sdma_soft_reset(gpu.mmio, 0);
  CHECK(gpu.regs.writes_to(grbm) == std::vector<uint64_t>({1u << 23, 0}));
  gpu.regs.clear_log();
  sdma_soft_reset(gpu.mmio, 2);
  CHECK(gpu.regs.write_count() == 0);

  gpu.regs.clear_log();
  sdma_set_trap(gpu.mmio, 1, true);
  CHECK(gpu.regs.writes_to(gpu.at(sdma_reg(reg::kSdma0Cntl, 1))) == std::vector<uint64_t>({1}));
}

// --- the kernel ring with a fake engine

// What the engine does when its doorbell is written: run the packets from its read pointer to the written pointer (bytes), then report
// the read pointer. GPU addresses inside the ring's GART range are translated to the ring's memory.
class FakeSdmaEngine {
 public:
  explicit FakeSdmaEngine(AmdNavi4xSdmaRing& ring) : ring_(ring) {}
  bool running = true;
  bool drop_writes = false;
  uint64_t doorbells = 0, last_doorbell = 0;
  uint64_t copies = 0, cache_requests = 0;
  uint32_t last_copy_control = 0;
  std::vector<std::string> errors;

  void rang(uint64_t pointer_bytes) {
    ++doorbells;
    last_doorbell = pointer_bytes;
    if (!running) return;
    const uint64_t target = pointer_bytes >> 2;
    ArrayView<uint32_t> words = ring_.ring_words();
    const uint64_t mask = words.size() - 1;
    while (rptr_ < target) {
      const uint64_t used = run(words, rptr_, mask, true);
      if (used == 0) return;
      rptr_ += used;
    }
    uint64_t* report = reinterpret_cast<uint64_t*>(ring_.writeback().subview(AmdNavi4xSdmaRing::kRptrOffset, 8).data());
    __atomic_store_n(report, rptr_ << 2, __ATOMIC_RELEASE);
  }
  uint64_t rptr() const { return rptr_; }

 private:
  uint32_t* cpu(uint64_t gpu_address, uint64_t bytes) {
    const uint64_t base = ring_.gpu_address(), total = uint64_t{ring_.ring_dwords()} * 4 + 4096;
    if (gpu_address < base || gpu_address - base > total || bytes > total - (gpu_address - base)) {
      errors.push_back("address outside the ring's mapping");
      return nullptr;
    }
    const uint64_t offset = gpu_address - base;
    uint8_t* memory = reinterpret_cast<uint8_t*>(ring_.ring_words().data());
    return reinterpret_cast<uint32_t*>(memory + offset);
  }
  // One packet at `at`; returns its length in dwords (0 on an error).
  uint64_t run(ArrayView<uint32_t> words, uint64_t at, uint64_t mask, bool in_ring) {
    auto w = [&](uint64_t i) { return words[(at + i) & mask]; };
    const uint32_t header = w(0);
    switch (header & 0xFF) {
      case 0: return ((header >> 16) & 0x3FFF) + 1;
      case 2: {
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32);
        const uint32_t count = w(3) + 1;
        uint32_t* target = cpu(address, uint64_t{count} * 4);
        if (!target) return 0;
        for (uint32_t i = 0; i < count; ++i) {
          if (!drop_writes) __atomic_store_n(target + i, w(4 + i), __ATOMIC_RELEASE);
        }
        return 4 + count;
      }
      case 4: {
        if (!in_ring) {
          errors.push_back("indirect inside an indirect buffer");
          return 0;
        }
        if (((at + 6) & 7) != 0) errors.push_back("indirect packet not ending 8-dword aligned");
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32);
        const uint32_t size = w(3);
        uint32_t* ib = cpu(address, uint64_t{size} * 4);
        if (!ib || (address & 31) != 0) return 0;
        ArrayView<uint32_t> ib_words(ib, size);
        for (uint64_t i = 0; i < size;) {
          const uint64_t used = run(ib_words, i, ~uint64_t{0}, false);
          if (used == 0) return 0;
          i += used;
        }
        return 6;
      }
      case 5: {
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32);
        uint32_t* target = cpu(address, 4);
        if (!target) return 0;
        __atomic_store_n(target, w(3), __ATOMIC_RELEASE);
        return 4;
      }
      case 1: {   // SDMA 7.0 linear copy: 8 dwords, CPV set, the eighth dword the compression control
        if (((header >> 8) & 0xFF) != 0 || (header & (1u << 19)) == 0) errors.push_back("copy without linear sub-opcode or CPV");
        const uint64_t bytes = uint64_t{w(1) & 0x3FFFFFFF} + 1;
        const uint64_t source = w(3) | (uint64_t{w(4)} << 32), destination = w(5) | (uint64_t{w(6)} << 32);
        uint8_t* s = reinterpret_cast<uint8_t*>(cpu(source, bytes));
        uint8_t* d = reinterpret_cast<uint8_t*>(cpu(destination, bytes));
        if (!s || !d) return 0;
        last_copy_control = w(7);
        for (uint64_t i = 0; i < bytes; ++i) d[i] = s[i];
        ++copies;
        return 8;
      }
      case 11: {   // constant fill of 32-bit values, "compress" set
        if ((header & (1u << 16)) == 0 || (header >> 30) != 2) errors.push_back("fill without compress or dword size");
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32), bytes = uint64_t{w(4) & 0x3FFFFFFF} + 1;
        uint32_t* target = cpu(address, bytes);
        if (!target) return 0;
        for (uint64_t i = 0; i < bytes / 4; ++i) __atomic_store_n(target + i, w(3), __ATOMIC_RELEASE);
        return 5;
      }
      case 12: {   // PTEPDE GEN: count entries of value | flags, value += increment
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32), flags = w(3) | (uint64_t{w(4)} << 32);
        uint64_t value = w(5) | (uint64_t{w(6)} << 32);
        const uint64_t count = uint64_t{w(9)} + 1;
        uint32_t* target = cpu(address, count * 8);
        if (!target) return 0;
        for (uint64_t i = 0; i < count; ++i, value += w(7)) {
          target[2 * i] = static_cast<uint32_t>(value | flags);
          target[2 * i + 1] = static_cast<uint32_t>((value | flags) >> 32);
        }
        return 10;
      }
      case 17:   // GCR request: nothing to model beyond counting it
        ++cache_requests;
        return 5;
      default:
        errors.push_back("unknown opcode " + std::to_string(header & 0xFF));
        return 0;
    }
  }

  AmdNavi4xSdmaRing& ring_;
  uint64_t rptr_ = 0;
};

struct RingRig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena;
  AmdNavi4xMemory memory;
  drivertest::RegisterModel doorbells{"doorbells", 4096};
  RingRig() : memory(gpu.mmio, vram, arena, hdp_remap(gpu.mmio, 4096, false), false) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
  }
  void attach(FakeSdmaEngine& engine, uint32_t index) {
    doorbells.define(doorbell::byte_offset(doorbell::kSdmaEngine[index])).width(8).on_write([&engine](uint64_t v) { engine.rang(v); });
  }
};

void test_ring() {
  RingRig rig;
  const uint64_t baseline = rig.arena.live_device_allocations();   // the memory manager's scratch and dummy pages
  AmdNavi4xSdmaRing ring(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 0);
  FakeSdmaEngine engine(ring);
  rig.attach(engine, 0);
  CHECK(ring.ring_test() == SdmaStatus::kNotReady && ring.start() == SdmaStatus::kNotReady && ring.preempt() == SdmaStatus::kNotReady);
  CHECK(ring.initialize(1000) == SdmaStatus::kBadConfig && ring.initialize(1u << 17) == SdmaStatus::kBadConfig);
  CHECK(ring.initialize(256) == SdmaStatus::kOk);
  CHECK(ring.initialize(256) == SdmaStatus::kNotReady);
  // The ring and its write-back page in two consecutive GART pages.
  const uint64_t first = (ring.gpu_address() - rig.memory.plan().mc.gart_start) / 4096;
  const uint64_t bus = reinterpret_cast<uint64_t>(ring.ring_words().data());
  CHECK((rig.memory.gart().entry(first) & AmdNavi4xPageFormat::kAddressMask) == bus);
  CHECK((rig.memory.gart().entry(first + 1) & AmdNavi4xPageFormat::kAddressMask) == bus + 4096);
  CHECK(ring.writeback_gpu(0) == ring.gpu_address() + 1024);
  CHECK(ring.submit([](amd_core::AmdCoreSdmaWriter&) {}) == SdmaStatus::kNotReady);

  CHECK(ring.start() == SdmaStatus::kOk && ring.started());
  CHECK(rig.gpu.regs.peek(rig.gpu.at(reg::kSdma0Queue0RbBase)) == static_cast<uint32_t>(ring.gpu_address() >> 8));
  CHECK(rig.gpu.regs.peek(rig.gpu.at(reg::kSdma0Queue0RbRptrAddrLo)) == static_cast<uint32_t>(ring.writeback_gpu(0)));
  CHECK((rig.gpu.regs.peek(rig.gpu.at(reg::kSdma0Cntl)) & 1u) == 1u);   // the trap enabled

  CHECK(ring.ring_test() == SdmaStatus::kOk);
  // Padded to 16 dwords; the shadow and the doorbell carry the pointer in bytes.
  CHECK(ring.wptr() == 16 && engine.last_doorbell == 64 && ring.rptr() == 16);
  const uint64_t shadow = *reinterpret_cast<uint64_t*>(ring.writeback().subview(AmdNavi4xSdmaRing::kWptrShadowOffset, 8).data());
  CHECK(shadow == 64);
  CHECK(ring.ib_test() == SdmaStatus::kOk);
  CHECK(engine.errors.empty());
  // Wrap-around: 256 dwords hold 16 submissions of 16; 40 more tests go round the ring.
  for (int i = 0; i < 40; ++i) CHECK(ring.ring_test() == SdmaStatus::kOk);
  CHECK(ring.ib_test() == SdmaStatus::kOk && ring.wptr() > 256 && engine.errors.empty());

  // An engine that stops: the test times out; the ring fills up and refuses without committing.
  engine.running = false;
  const uint64_t t0 = rig.gpu.time.now_us();
  CHECK(ring.ring_test() == SdmaStatus::kTimeout && rig.gpu.time.now_us() - t0 >= kDeviceTimeoutUs);
  SdmaStatus status = SdmaStatus::kOk;
  int accepted = 0;
  const uint32_t one[1] = {1};
  while (status == SdmaStatus::kOk && accepted < 64) {
    status = ring.submit([&](amd_core::AmdCoreSdmaWriter& w) { w.write_linear(ring.writeback_gpu(0x200), ArrayView<const uint32_t>(one, 1)); });
    accepted += status == SdmaStatus::kOk;
  }
  CHECK(status == SdmaStatus::kFull && accepted == 14);   // 15 x 16 dwords used (one test already pending), never the whole ring
  const uint64_t doorbells = engine.doorbells, wptr = ring.wptr();
  CHECK(ring.submit([&](amd_core::AmdCoreSdmaWriter& w) { w.nop(1); }) == SdmaStatus::kFull);
  CHECK(engine.doorbells == doorbells && ring.wptr() == wptr);
  // The engine runs again: everything pending executes and the tests pass once more.
  engine.running = true;
  CHECK(ring.ring_test() == SdmaStatus::kFull);   // still full until the engine is rung
  engine.rang(ring.wptr() << 2);
  CHECK(ring.ring_test() == SdmaStatus::kOk && engine.errors.empty());
  // The write that never lands: both tests time out.
  engine.drop_writes = true;
  CHECK(ring.ring_test() == SdmaStatus::kTimeout && ring.ib_test() == SdmaStatus::kTimeout);
  engine.drop_writes = false;

  // Preemption: the trailing fence lands, PREEMPT pulsed 1 then 0; with the engine stopped the poll times out and PREEMPT still ends 0.
  rig.gpu.regs.clear_log();
  CHECK(ring.preempt() == SdmaStatus::kOk);
  CHECK(*reinterpret_cast<uint32_t*>(ring.writeback().subview(AmdNavi4xSdmaRing::kTrailingFenceOffset, 4).data()) == 1);
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kSdma0Queue0Preempt)) == std::vector<uint64_t>({1, 0}));
  engine.running = false;
  CHECK(ring.preempt() == SdmaStatus::kTimeout && rig.gpu.regs.peek(rig.gpu.at(reg::kSdma0Queue0Preempt)) == 0);
  engine.running = true;
  engine.rang(ring.wptr() << 2);
  CHECK(*reinterpret_cast<uint32_t*>(ring.writeback().subview(AmdNavi4xSdmaRing::kTrailingFenceOffset, 4).data()) == 2);

  // A restore keeps the write pointer: the registers get it in bytes.
  const uint64_t saved = ring.wptr();
  CHECK(ring.start(true) == SdmaStatus::kOk && ring.wptr() == saved);
  CHECK(rig.gpu.regs.peek(rig.gpu.at(reg::kSdma0Queue0RbWptr)) == static_cast<uint32_t>(saved << 2));
  // Shut down: the GART pages are free again and the entries cleared.
  ring.shutdown();
  CHECK(!ring.started() && rig.memory.gart().entry(first) == 0 && rig.arena.live_device_allocations() == baseline);
  const Optional<uint64_t> again = rig.memory.gart().allocate(2);
  CHECK(again.has_value() && again.value() == first);
  CHECK(rig.vram.violations().empty() && rig.gpu.regs.violations().empty() && rig.doorbells.violations().empty());
}

void test_ring_engine1_and_failures() {
  RingRig rig;
  AmdNavi4xSdmaRing ring(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 1);
  FakeSdmaEngine engine(ring);
  rig.attach(engine, 1);
  CHECK(ring.initialize(1024) == SdmaStatus::kOk && ring.start() == SdmaStatus::kOk);
  CHECK(rig.gpu.regs.peek(rig.gpu.at(sdma_reg(reg::kSdma0Queue0DoorbellOffset, 1))) == (doorbell::dword_index(0x10A) << 2));
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(s2a_register(S2aEntry::kSdma))).empty());
  CHECK(ring.ring_test() == SdmaStatus::kOk && ring.ib_test() == SdmaStatus::kOk && engine.errors.empty());
  ring.shutdown();

  // System memory running out; then the GART full.
  const uint64_t baseline = rig.arena.live_device_allocations();
  AmdNavi4xSdmaRing bad(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 0);
  rig.arena.fail_after(0, true);
  CHECK(bad.initialize(256) == SdmaStatus::kNoMemory);
  rig.arena.clear_failures();
  const Optional<uint64_t> all = rig.memory.gart().allocate(rig.memory.gart().pages());
  CHECK(all.has_value());
  CHECK(bad.initialize(256) == SdmaStatus::kNoMemory && rig.arena.live_device_allocations() == baseline);
  CHECK(rig.memory.gart().release(all.value()));
  CHECK(bad.initialize(256) == SdmaStatus::kOk);
  AmdNavi4xSdmaRing wrong(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 2);
  CHECK(wrong.initialize(256) == SdmaStatus::kBadConfig);
}

// Several threads submitting on one ring: every write lands and the pointers stay consistent.
void test_threads() {
  RingRig rig;
  AmdNavi4xSdmaRing ring(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 0);
  FakeSdmaEngine engine(ring);
  std::mutex engine_lock;
  rig.doorbells.define(doorbell::byte_offset(doorbell::kSdmaEngine[0])).width(8).on_write([&](uint64_t v) {
    std::lock_guard<std::mutex> guard(engine_lock);
    if (v >> 2 > engine.rptr()) engine.rang(v);
  });
  CHECK(ring.initialize(4096) == SdmaStatus::kOk && ring.start() == SdmaStatus::kOk);
  constexpr int kThreads = 4, kEach = 50;
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        const uint32_t value[1] = {static_cast<uint32_t>(t * 1000 + i)};
        const uint64_t slot = ring.writeback_gpu(0x400 + uint64_t(t) * 4);
        if (ring.submit([&](amd_core::AmdCoreSdmaWriter& w) { w.write_linear(slot, ArrayView<const uint32_t>(value, 1)); }) != SdmaStatus::kOk) {
          failures.fetch_add(1);
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures.load() == 0 && ring.wptr() == uint64_t{kThreads} * kEach * 16 && engine.rptr() == ring.wptr());
  for (int t = 0; t < kThreads; ++t) {
    const uint32_t last = *reinterpret_cast<uint32_t*>(ring.writeback().subview(0x400 + uint64_t(t) * 4, 4).data());
    CHECK(last == static_cast<uint32_t>(t * 1000 + kEach - 1));
  }
  CHECK(engine.errors.empty());
}

// RLC safe mode that acknowledges (CMD cleared when the enter request, CMD | MESSAGE 1, is written).
void acknowledge_safe_mode(FakeNavi4xGpu& gpu) {
  const uint64_t safe = gpu.at(reg::kRlcSafeMode);
  gpu.regs.define(safe).on_write([&gpu, safe](uint64_t value) {
    if (value == 3) gpu.regs.poke_bits(safe, 0, 1);
  });
}
std::vector<uint64_t> reset_writes(FakeNavi4xGpu& gpu, reg::Reg r) { return gpu.regs.writes_to(gpu.at(r)); }
bool inside_safe_mode(FakeNavi4xGpu& gpu) {
  const auto w = gpu.regs.writes();
  const uint64_t safe = gpu.at(reg::kRlcSafeMode);
  return !w.empty() && w.front().offset == safe && w.front().value == 3 && w.back().offset == safe && w.back().value == 1;
}

void test_sdma_queue() {
  FakeNavi4xGpu gpu;
  acknowledge_safe_mode(gpu);
  RlcSafeMode safe(gpu.mmio);
  gpu.regs.define(gpu.at(reg::kSdma1QueueResetReq)).self_clearing(0xFF, 2);
  CHECK(reset_sdma_queue(gpu.mmio, safe, 1, 3) == QueueResetStatus::kOk);
  CHECK(reset_writes(gpu, reg::kSdma1QueueResetReq) == std::vector<uint64_t>({1u << 3}) && reset_writes(gpu, reg::kSdma0QueueResetReq).empty());
  CHECK(gpu.regs.read_count(gpu.at(reg::kSdma1QueueResetReq)) == 3 && inside_safe_mode(gpu));
  // The request never clears.
  FakeNavi4xGpu stuck;
  acknowledge_safe_mode(stuck);
  RlcSafeMode stuck_safe(stuck.mmio);
  CHECK(reset_sdma_queue(stuck.mmio, stuck_safe, 0, 0, 100) == QueueResetStatus::kTimeout);
  CHECK(reset_writes(stuck, reg::kSdma0QueueResetReq) == std::vector<uint64_t>({1}));
  FakeNavi4xGpu bad;
  RlcSafeMode bad_safe(bad.mmio);
  CHECK(reset_sdma_queue(bad.mmio, bad_safe, 2, 0) == QueueResetStatus::kBadQueue);
  CHECK(reset_sdma_queue(bad.mmio, bad_safe, 0, 8) == QueueResetStatus::kBadQueue && bad.regs.write_count() == 0);
}

// --- 15.4 SDMA queue recovery ------------------------------------------------------------------------------------------------------------------------------------

// An SDMA engine that keeps its read pointer across the queue reset (the queue is reprogrammed from the saved pointers) and runs NOP and
// WRITE (linear) packets.
class SdmaEngine {
 public:
  explicit SdmaEngine(AmdNavi4xSdmaRing& ring) : ring_(ring) {}
  bool running = true;
  std::vector<std::string> errors;
  uint64_t last = 0;
  void rang(uint64_t bytes) {
    last = bytes;
    if (!running) return;
    const ArrayView<uint32_t> words = ring_.ring_words();
    const uint64_t mask = words.size() - 1;
    while (rptr_ < (bytes >> 2)) {
      const uint32_t header = words[rptr_ & mask];
      uint64_t length = 0;
      if ((header & 0xFF) == 0) {
        length = ((header >> 16) & 0x3FFF) + 1;
      } else if ((header & 0xFF) == 2) {
        const uint64_t address = words[(rptr_ + 1) & mask] | uint64_t{words[(rptr_ + 2) & mask]} << 32;
        const uint32_t count = words[(rptr_ + 3) & mask] + 1;
        if (address < ring_.writeback_gpu(0) || address + 4ull * count > ring_.writeback_gpu(4096)) {
          errors.push_back("write outside the write-back page");
          return;
        }
        uint8_t* page = ring_.writeback().data();
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t value = words[(rptr_ + 4 + i) & mask];
          __builtin_memcpy(page + (address - ring_.writeback_gpu(0)) + 4 * i, &value, 4);
        }
        length = 4 + count;
      } else {
        errors.push_back("unexpected SDMA opcode");
        return;
      }
      rptr_ += length;
    }
    const uint64_t report = rptr_ << 2;
    __builtin_memcpy(ring_.writeback().data() + AmdNavi4xSdmaRing::kRptrOffset, &report, 8);
  }

 private:
  AmdNavi4xSdmaRing& ring_;
  uint64_t rptr_ = 0;
};

void test_recover_sdma() {
  FakeNavi4xGpu gpu;
  acknowledge_safe_mode(gpu);
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena;
  AmdNavi4xMemory memory(gpu.mmio, vram, arena, hdp_remap(gpu.mmio, 4096, false), false);
  gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
  gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
  CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
  drivertest::RegisterModel doorbells{"doorbells", 4096};
  RlcSafeMode safe(gpu.mmio);

  AmdNavi4xSdmaRing ring(gpu.mmio, arena, memory.gart(), doorbells, 1);
  SdmaEngine engine(ring);
  doorbells.define(doorbell::byte_offset(doorbell::kSdmaEngine[1])).width(8).on_write([&engine](uint64_t v) { engine.rang(v); });
  CHECK(recover_sdma_ring(gpu.mmio, safe, ring) == QueueResetStatus::kBadQueue);   // not started
  CHECK(ring.initialize(256) == SdmaStatus::kOk && ring.start() == SdmaStatus::kOk && ring.ring_test() == SdmaStatus::kOk);
  engine.running = false;
  CHECK(ring.ring_test() == SdmaStatus::kTimeout);
  const uint64_t wptr = ring.wptr();
  gpu.regs.define(gpu.at(reg::kSdma1QueueResetReq)).self_clearing(0xFF, 1);
  gpu.regs.clear_log();
  engine.running = true;
  CHECK(recover_sdma_ring(gpu.mmio, safe, ring) == QueueResetStatus::kOk);
  CHECK(reset_writes(gpu, reg::kSdma1QueueResetReq) == std::vector<uint64_t>({1}));
  // Reprogrammed from the saved write pointer (in bytes << 2 in the ring registers' units: the start keeps the driver's pointer).
  CHECK(ring.wptr() > wptr && ring.started() && engine.errors.empty());
  // The reset request that never clears: reported, the ring not reprogrammed.
  gpu.regs.define(gpu.at(reg::kSdma1QueueResetReq)).self_clearing(0, 0);
  gpu.regs.poke(gpu.at(reg::kSdma1QueueResetReq), 1);
  gpu.regs.clear_log();
  CHECK(recover_sdma_ring(gpu.mmio, safe, ring, 100) == QueueResetStatus::kTimeout);
  CHECK(reset_writes(gpu, sdma_reg(reg::kSdma0Queue0RbCntl, 1)).empty());
  ring.shutdown();
}

// 10.6 / 13.3 SDMA 7.0 packet forms, dword by dword, and every refusal (which writes nothing).
void test_sdma7_packets() {
  using namespace hardware::amd_navi4x::sdma7;
  uint32_t p[10];
  auto view = [&](uint32_t n) { return ArrayView<uint32_t>(p, n); };
  auto untouched = [&](uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
      if (p[i] != 0xA5A5A5A5u) return false;
    }
    return true;
  };
  auto poison = [&] { for (uint32_t& w : p) w = 0xA5A5A5A5u; };

  // Linear copy: opcode 1, sub-opcode 0, CPV (bit 19), TMZ (bit 18) on request, count = bytes - 1, the compression dword last.
  poison();
  CHECK(encode_copy(view(8), 0x0000123456789ABCull, 0x00000FEDCBA98760ull, 4096, 0x1234));
  const uint32_t copy[8] = {0x00080001u, 4095, 0, 0x56789ABCu, 0x1234, 0xCBA98760u, 0xFED, 0x1234};
  CHECK(std::equal(copy, copy + 8, p));
  CHECK(encode_copy(view(8), 0, 0, kMaxCopyBytes, 0, true) && p[0] == 0x000C0001u && p[1] == 0x3FFFFFFFu);
  poison();
  CHECK(!encode_copy(view(8), 0, 0, 0) && !encode_copy(view(8), 0, 0, kMaxCopyBytes + 1) && !encode_copy(view(7), 0, 0, 4) &&
        !encode_copy(view(8), ~uint64_t{0} - 2, 0, 4) && !encode_copy(view(8), 0, ~uint64_t{0}, 2) && untouched(8));

  // Constant fill: opcode 11, compress (bit 16), fill size 2 (bits 31:30), count = bytes - 1.
  CHECK(encode_fill(view(5), 0x0000000200001000ull, 0xDEADBEEF, 256));
  const uint32_t fill[5] = {0x8001000Bu, 0x00001000, 2, 0xDEADBEEF, 255};
  CHECK(std::equal(fill, fill + 5, p));
  poison();
  CHECK(!encode_fill(view(5), 0x1000, 0, 0) && !encode_fill(view(5), 0x1000, 0, 6) && !encode_fill(view(5), 0x1002, 0, 4) &&
        !encode_fill(view(5), 0x1000, 0, kMaxFillBytes + 4) && !encode_fill(view(4), 0x1000, 0, 4) &&
        !encode_fill(view(5), ~uint64_t{0} - 3, 0, 8) && untouched(5));

  // PTEPDE GEN: opcode 12, sub-opcode 0; destination, flags, first value, increment, 0, count - 1.
  CHECK(encode_pte_gen(view(10), 0x0000000300000040ull, 0x8000000000000071ull, 0x0000000012345000ull, 0x1000, 16));
  const uint32_t pte[10] = {0x0000000Cu, 0x40, 3, 0x71, 0x80000000u, 0x12345000u, 0, 0x1000, 0, 15};
  CHECK(std::equal(pte, pte + 10, p));
  poison();
  CHECK(!encode_pte_gen(view(10), 0x40, 0, 0, 0, 0) && !encode_pte_gen(view(10), 0x44, 0, 0, 0, 1) &&
        !encode_pte_gen(view(10), 0x40, 0, 0, 0, kMaxPteGenEntries + 1) && !encode_pte_gen(view(9), 0x40, 0, 0, 0, 1) &&
        !encode_pte_gen(view(10), ~uint64_t{0} - 7, 0, 0, 0, 2) && untouched(10));
  CHECK(encode_pte_gen(view(10), 0x40, 0, 0, 8, kMaxPteGenEntries) && p[9] == kMaxPteGenEntries - 1);

  // GCR request: the kernel's full flush (base and limit 0) is control 0xC3A1 in dword 2 bits 31:16 and nothing in dword 3.
  CHECK(kGcrFullFlush == 0xC3A1u);
  CHECK(encode_gcr(view(5), 0, 0, kGcrFullFlush, 0));
  const uint32_t gcr[5] = {17, 0, 0xC3A10000u, 0, 0};
  CHECK(std::equal(gcr, gcr + 5, p));
  CHECK(encode_gcr(view(5), 0x0000123456789A80ull, 0x0000FFFFFFFFFF80ull, 0x70001, 5));
  const uint32_t ranged[5] = {17, 0x56789A80u, 0x00011234u, 0xFFFFFF87u, 0x0500FFFFu};
  CHECK(std::equal(ranged, ranged + 5, p));
  poison();
  CHECK(!encode_gcr(view(5), 0x40, 0x80, 0, 0) && !encode_gcr(view(5), 0x100, 0x80, 0, 0) && !encode_gcr(view(5), 0, kVaLimit, 0, 0) &&
        !encode_gcr(view(5), 0, 0, 1u << 19, 0) && !encode_gcr(view(5), 0, 0, 0, 16) && !encode_gcr(view(4), 0, 0, 0, 0) && untouched(5));

  // 13.3 DCC move control: read decompressed (2), write compressed (1) or uncompressed (2), bit 26 set.
  CopyCompression c;
  c.data_format = 0x2A;
  c.number_type = 5;
  c.max_compressed_block = 2;
  const Optional<uint32_t> dcc = dcc_copy_control(c);
  CHECK(dcc.has_value() && dcc.value() == (0x2Au | (5u << 9) | (2u << 16) | (1u << 18) | (2u << 24) | (1u << 26)));
  c.write_compression_disabled = true;
  const Optional<uint32_t> plain = dcc_copy_control(c);
  CHECK(plain.has_value() && ((plain.value() >> 18) & 3) == 2);
  c.data_format = 0x40;
  CHECK(!dcc_copy_control(c).has_value());
  c.data_format = 0;
  c.number_type = 8;
  CHECK(!dcc_copy_control(c).has_value());
  c.number_type = 0;
  c.max_compressed_block = 4;
  CHECK(!dcc_copy_control(c).has_value());

  // Runs of packets of at most 2^30 bytes: 2^31 + 4 bytes is three copies (2^30, 2^30, 4).
  const uint64_t bytes = (2ull << 30) + 4;
  CHECK(copy_run_dwords(0) == 0 && copy_run_dwords(1) == 8 && copy_run_dwords(kMaxCopyBytes) == 8 && copy_run_dwords(bytes) == 24);
  CHECK(fill_run_dwords(bytes) == 15 && copy_run_dwords(~uint64_t{0}) == (uint64_t{1} << 34) * 8);
  std::vector<uint32_t> run(24);
  CHECK(encode_copy_run(ArrayView<uint32_t>(run.data(), 24), 0x100000000ull, 0x900000000ull, bytes, 7));
  CHECK(run[1] == 0x3FFFFFFFu && run[9] == 0x3FFFFFFFu && run[17] == 3);
  CHECK(run[11] == 0x40000000u && run[12] == 1 && run[19] == 0x80000000u && run[20] == 1 && run[23] == 7);   // sources advance
  CHECK(run[21] == 0x80000000u && run[22] == 9);
  CHECK(!encode_copy_run(ArrayView<uint32_t>(run.data(), 16), 0, 0, bytes) && !encode_copy_run(ArrayView<uint32_t>(run.data(), 0), 0, 0, 0));
  std::vector<uint32_t> fills(15);
  CHECK(encode_fill_run(ArrayView<uint32_t>(fills.data(), 15), 0x1000, 0x5A, bytes));
  CHECK(fills[4] == 0x3FFFFFFFu && fills[9] == 0x3FFFFFFFu && fills[14] == 3 && fills[11] == 0x80001000u && fills[12] == 0);
  CHECK(!encode_fill_run(ArrayView<uint32_t>(fills.data(), 15), 0x1000, 0, bytes - 2));
}

// The packets on a ring: copy, fill, PTE generation and a cache request executed by the fake engine, padded to 16 dwords and committed
// through the shadow and the doorbell; refusals commit nothing.
void test_submit_words() {
  using namespace hardware::amd_navi4x::sdma7;
  RingRig rig;
  AmdNavi4xSdmaRing ring(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 0);
  FakeSdmaEngine engine(ring);
  rig.attach(engine, 0);
  const uint32_t one[1] = {0};
  CHECK(ring.submit_words(ArrayView<const uint32_t>(one, 1)) == SdmaStatus::kNotReady);
  CHECK(ring.initialize(256) == SdmaStatus::kOk && ring.start() == SdmaStatus::kOk);
  CHECK(ring.submit_words(ArrayView<const uint32_t>()) == SdmaStatus::kBadConfig && ring.wptr() == 0 && engine.doorbells == 0);

  uint32_t* wb = reinterpret_cast<uint32_t*>(ring.writeback().data());
  for (uint32_t i = 0; i < 16; ++i) wb[0x400 / 4 + i] = 0x1000 + i;
  wb[0x600 / 4 + 8] = 0;   // the word after the fill stays untouched
  uint32_t packets[kCopyDwords + kFillDwords + kPteGenDwords + kGcrDwords];
  ArrayView<uint32_t> all(packets, sizeof(packets) / 4);
  CHECK(encode_copy(all.subview(0, kCopyDwords), ring.writeback_gpu(0x400), ring.writeback_gpu(0x500), 64, 0x77));
  CHECK(encode_fill(all.subview(8, kFillDwords), ring.writeback_gpu(0x600), 0xFEEDF00D, 32));
  CHECK(encode_pte_gen(all.subview(13, kPteGenDwords), ring.writeback_gpu(0x800), 0x71, 0x200000000ull, 0x1000, 4));
  CHECK(encode_gcr(all.subview(23, kGcrDwords), 0, 0, kGcrFullFlush, 0));
  CHECK(ring.submit_words(ArrayView<const uint32_t>(packets, sizeof(packets) / 4)) == SdmaStatus::kOk);
  CHECK(ring.wptr() == 32 && engine.last_doorbell == 128 && ring.rptr() == 32 && engine.errors.empty());   // 28 dwords + a 4-dword NOP
  CHECK(engine.copies == 1 && engine.last_copy_control == 0x77 && engine.cache_requests == 1);
  for (uint32_t i = 0; i < 16; ++i) CHECK(wb[0x500 / 4 + i] == 0x1000 + i);
  for (uint32_t i = 0; i < 8; ++i) CHECK(wb[0x600 / 4 + i] == 0xFEEDF00Du);
  CHECK(wb[0x600 / 4 + 8] == 0);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t entry = wb[0x800 / 4 + 2 * i] | (uint64_t{wb[0x800 / 4 + 2 * i + 1]} << 32);
    CHECK(entry == ((0x200000000ull + 0x1000ull * i) | 0x71));
  }
  // Exactly 16 dwords need no padding; the tests still pass after (the ring keeps its alignment).
  uint32_t two_fills[10];
  CHECK(encode_fill(ArrayView<uint32_t>(two_fills, 5), ring.writeback_gpu(0x600), 1, 4) &&
        encode_fill(ArrayView<uint32_t>(two_fills + 5, 5), ring.writeback_gpu(0x604), 2, 4));
  std::vector<uint32_t> sixteen(two_fills, two_fills + 10);
  sixteen.resize(16, 0);   // six one-dword NOPs
  CHECK(ring.submit_words(ArrayView<const uint32_t>(sixteen.data(), 16)) == SdmaStatus::kOk && ring.wptr() == 48);
  CHECK(wb[0x600 / 4] == 1 && wb[0x604 / 4] == 2 && ring.ring_test() == SdmaStatus::kOk && engine.errors.empty());
  // Wrapping: the packets cross the end of the 256-dword ring.
  for (int i = 0; i < 20; ++i) {
    CHECK(ring.submit_words(ArrayView<const uint32_t>(packets, sizeof(packets) / 4)) == SdmaStatus::kOk);
  }
  CHECK(ring.wptr() > 256 && engine.errors.empty() && engine.copies == 21);
  // More than the room: refused, nothing committed.
  engine.running = false;
  std::vector<uint32_t> big(300, 0);
  const uint64_t wptr = ring.wptr(), doorbells = engine.doorbells;
  CHECK(ring.submit_words(ArrayView<const uint32_t>(big.data(), big.size())) == SdmaStatus::kFull);
  CHECK(ring.wptr() == wptr && engine.doorbells == doorbells);
  // Room for the packets but not their padding: refused too (room 255, 241 packets + 15 padding).
  std::vector<uint32_t> almost(241, 0);
  CHECK(ring.submit_words(ArrayView<const uint32_t>(almost.data(), almost.size())) == SdmaStatus::kFull && ring.wptr() == wptr);
  ring.shutdown();
  CHECK(rig.vram.violations().empty() && rig.gpu.regs.violations().empty() && rig.doorbells.violations().empty());
}

}  // namespace

int main() {
  test_sdma7_packets();
  test_submit_words();
  test_sdma_queue();
  test_recover_sdma();
  test_queue_start();
  test_hang_count();
  test_stop_idle_reset();
  test_ring();
  test_ring_engine1_and_failures();
  test_threads();
  if (g_failed) {
    printf("AmdNavi4xSdmaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xSdmaTest: all passed\n");
  return 0;
}
