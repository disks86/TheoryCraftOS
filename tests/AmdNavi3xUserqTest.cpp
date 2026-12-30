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

// Host test of the GC 11 user queues (M2; Navi3x.md 17.2, 10.3, 10.7, 14.4): the user-queue MQDs of the three engines checked field by
// field against 10.3 / 10.7 (RB_NON_PRIV without KMD_QUEUE, the shadow / CSA / EOP / fence addresses, the priorities, TMZ), every refusal
// with nothing written; the GTT page pool over the real kernel memory (zeroed runs, chunks taken and given back, exhaustion, stray frees,
// several threads); the device side (seq64 area, init / fini) under AmdCore's AmdCoreUserqManager end to end: CREATE writes the GC 11
// MQD into the pool with the seq64 slot as the fence address and sends ADD_QUEUE to AmdgpuCore's MES model, USERQ_SIGNAL's fence
// signals on the end-of-pipe interrupt of the queue's doorbell, FREE sends REMOVE_QUEUE and gives every page back; no MES (ENODEV),
// MES traffic held off during a recovery (a create waits for resume_mes), the watchdog's reset request, and a failed removal.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdCoreMes.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xUserqDevice.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using amd_core::UserqMqdProperties;
using amdcoretest::FakeAmdCoreMes;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
namespace uq = hardware::amd_core::userq;
namespace gcr = hardware::amd_navi3x::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0000008000000000ull;
constexpr uint64_t kVramBytes = 1ull << 30;
constexpr uint64_t kGartStart = 0x00007FFF00000000ull;
constexpr uint64_t kGartBytes = 64ull << 20;
constexpr uint64_t kVisible = 8ull << 20;

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// --- MQDs ---------------------------------------------------------------------------------------------------------------------------------

UserqMqdProperties gfx_props() {
  UserqMqdProperties p;
  p.ip_type = uq::kIpGfx;
  p.queue_va = 0x0000'1234'5600'0000ull;
  p.queue_bytes = 64 * 1024;
  p.rptr_va = 0x0000'1234'5700'0010ull;
  p.wptr_va = 0x0000'1234'5700'0018ull;
  p.mqd_gpu_address = 0x0000'7FFF'0010'2000ull;
  p.doorbell_index = 0x0812;
  p.fence_address = 0x0000'7FFF'0020'0040ull;
  p.shadow_va = 0x0000'1234'6000'0000ull;
  p.csa_va = 0x0000'1234'6002'0000ull;
  return p;
}

struct Mqd {
  explicit Mqd(uint32_t dwords = 512, uint32_t fill = 0xAAAAAAAAu) : words(dwords, fill) {}
  // The words' storage as bytes (uint32_t storage is 4-byte aligned and lives as long as this object).
  ByteView bytes() { return ByteView(reinterpret_cast<uint8_t*>(words.data()), words.size() * 4); }
  bool untouched(uint32_t fill = 0xAAAAAAAAu) const {
    for (uint32_t w : words) {
      if (w != fill) return false;
    }
    return true;
  }
  uint32_t operator[](uint32_t i) const { return words[i]; }
  std::vector<uint32_t> words;
};

void test_sizes() {
  CHECK(userq_mqd_bytes(uq::kIpGfx, true) == 2048 && userq_mqd_bytes(uq::kIpCompute, true) == 2048 && userq_mqd_bytes(uq::kIpDma, true) == 512);
  CHECK(userq_mqd_bytes(uq::kIpGfx, false) == 0 && userq_mqd_bytes(uq::kIpDma, false) == 0 && userq_mqd_bytes(3, true) == 0);
  CHECK(userq_gfx_shadow_info().shadow_bytes == 73728 && userq_gfx_shadow_info().csa_bytes == 484);
  // The priorities (open gap of the status file: the mapping is the unit's).
  CHECK(userq_hqd_priority(uq::kPriorityNormalLow).pipe == 1 && userq_hqd_priority(uq::kPriorityNormalLow).queue == 0);
  CHECK(userq_hqd_priority(uq::kPriorityLow).pipe == 0 && !userq_hqd_priority(uq::kPriorityLow).gfx_high);
  CHECK(userq_hqd_priority(uq::kPriorityNormalHigh).pipe == 1 && !userq_hqd_priority(uq::kPriorityNormalHigh).gfx_high);
  const UserqHqdPriority high = userq_hqd_priority(uq::kPriorityHigh);
  CHECK(high.pipe == 2 && high.queue == 15 && high.gfx_high);
}

void test_gfx_mqd() {
  namespace m = mqd::gfx;
  Mqd q;
  const UserqMqdProperties p = gfx_props();
  CHECK(userq_build_mqd(p, UserqRegisterDefaults{}, q.bytes()) == 0);
  const uint32_t cntl = q[m::kCpGfxHqdCntl];
  CHECK(gcr::CpGfxHqdCntl::kRbNonPriv.take(cntl) == 1 && gcr::CpGfxHqdCntl::kKmdQueue.take(cntl) == 0);
  CHECK(gcr::CpGfxHqdCntl::kRbBufsz.take(cntl) == 13 && gcr::CpGfxHqdCntl::kRbBlksz.take(cntl) == 11);   // log2(64 KiB / 4) - 1
  CHECK(gcr::CpGfxHqdCntl::kTmzMatch.take(cntl) == 0);
  CHECK(q[m::kCpGfxHqdBase] == lo(p.queue_va >> 8) && q[m::kCpGfxHqdBaseHi] == hi(p.queue_va >> 8));
  CHECK(q[m::kCpGfxHqdRptrAddr] == lo(p.rptr_va) && q[m::kCpGfxHqdRptrAddrHi] == (hi(p.rptr_va) & 0xFFFF));
  CHECK(q[m::kCpRbWptrPollAddrLo] == lo(p.wptr_va) && q[m::kCpRbWptrPollAddrHi] == (hi(p.wptr_va) & 0xFFFF));
  CHECK(q[m::kCpMqdBaseAddr] == lo(p.mqd_gpu_address) && q[m::kCpMqdBaseAddrHi] == hi(p.mqd_gpu_address));
  CHECK(q[m::kShadowBaseLo] == lo(p.shadow_va) && q[m::kShadowBaseHi] == hi(p.shadow_va));
  CHECK(q[m::kFwWorkAreaBaseLo] == lo(p.csa_va) && q[m::kFwWorkAreaBaseHi] == hi(p.csa_va));
  CHECK(q[m::kFenceAddressLo] == lo(p.fence_address) && q[m::kFenceAddressHi] == hi(p.fence_address));
  CHECK(q[m::kGdsBkupBaseLo] == 0 && q[m::kGdsBkupBaseHi] == 0);
  CHECK(gcr::CpRbDoorbellControl::kDoorbellOffset.take(q[m::kCpRbDoorbellControl]) == 0x0812 &&
        gcr::CpRbDoorbellControl::kDoorbellEn.take(q[m::kCpRbDoorbellControl]) == 1);
  CHECK(q[m::kCpGfxHqdQueuePriority] == 0 && q[m::kCpGfxHqdVmid] == 0 && q[m::kCpGfxHqdActive] == 1);
  CHECK(q[m::kCpGfxHqdWptr] == 0 && q[m::kCpGfxHqdRptr] == 0);
  // High priority and a secure queue.
  UserqMqdProperties h = p;
  h.priority = uq::kPriorityHigh;
  h.secure = true;
  CHECK(userq_build_mqd(h, UserqRegisterDefaults{}, q.bytes()) == 0);
  CHECK(gcr::CpGfxHqdQueuePriority::kPriorityLevel.take(q[m::kCpGfxHqdQueuePriority]) == 1);
  CHECK(gcr::CpGfxHqdCntl::kTmzMatch.take(q[m::kCpGfxHqdCntl]) == 1);
}

void test_compute_mqd() {
  namespace m = mqd::compute;
  Mqd q;
  UserqMqdProperties p = gfx_props();
  p.ip_type = uq::kIpCompute;
  p.shadow_va = p.csa_va = 0;
  p.eop_va = 0x0000'1234'6100'0000ull;
  p.priority = uq::kPriorityNormalHigh;
  CHECK(userq_build_mqd(p, UserqRegisterDefaults{}, q.bytes()) == 0);
  const uint32_t pq = q[m::kCpHqdPqControl];
  CHECK(gcr::CpHqdPqControl::kPrivState.take(pq) == 0 && gcr::CpHqdPqControl::kKmdQueue.take(pq) == 0 && gcr::CpHqdPqControl::kTmz.take(pq) == 0);
  CHECK(gcr::CpHqdPqControl::kQueueSize.take(pq) == 13 && gcr::CpHqdPqControl::kTunnelDispatch.take(pq) == 0);
  CHECK(q[m::kHeader] == kComputeMqdHeader && q[m::kCpHqdActive] == 0);
  CHECK(q[m::kCpHqdEopBaseAddrLo] == lo(p.eop_va >> 8) && q[m::kCpHqdEopBaseAddrHi] == hi(p.eop_va >> 8));
  CHECK(gcr::CpHqdEopControl::kEopSize.take(q[m::kCpHqdEopControl]) == 8);
  CHECK(q[m::kCpHqdPqBaseLo] == lo(p.queue_va >> 8) && q[m::kCpHqdPqBaseHi] == hi(p.queue_va >> 8));
  CHECK(q[m::kCpHqdPqRptrReportAddrLo] == lo(p.rptr_va) && q[m::kCpHqdPqWptrPollAddrLo] == lo(p.wptr_va));
  CHECK(q[m::kFenceAddressLo] == lo(p.fence_address) && q[m::kFenceAddressHi] == hi(p.fence_address));
  CHECK(gcr::CpHqdPqDoorbellControl::kDoorbellOffset.take(q[m::kCpHqdPqDoorbellControl]) == 0x0812);
  CHECK(q[m::kCpHqdPipePriority] == 1 && q[m::kCpHqdQueuePriority] == 0);
  p.priority = uq::kPriorityHigh;
  p.secure = true;
  CHECK(userq_build_mqd(p, UserqRegisterDefaults{}, q.bytes()) == 0);
  CHECK(q[m::kCpHqdPipePriority] == 2 && q[m::kCpHqdQueuePriority] == 15 && gcr::CpHqdPqControl::kTmz.take(q[m::kCpHqdPqControl]) == 1);
  p.priority = uq::kPriorityLow;
  CHECK(userq_build_mqd(p, UserqRegisterDefaults{}, q.bytes()) == 0 && q[m::kCpHqdPipePriority] == 0);
}

void test_sdma_mqd() {
  namespace m = mqd::sdma;
  Mqd q(128);
  UserqMqdProperties p = gfx_props();
  p.ip_type = uq::kIpDma;
  p.shadow_va = 0;
  p.csa_va = 0x0000'1234'6200'0020ull;
  UserqRegisterDefaults defaults;
  defaults.sdma_ib_cntl = 0x00000101;
  CHECK(userq_build_mqd(p, defaults, q.bytes()) == 0);
  const uint32_t cntl = q[m::kSdmaxRlcxRbCntl];
  CHECK(gcr::Sdma0Queue0RbCntl::kRbSize.take(cntl) == 14 && gcr::Sdma0Queue0RbCntl::kRptrWritebackEnable.take(cntl) == 1 &&
        gcr::Sdma0Queue0RbCntl::kRptrWritebackTimer.take(cntl) == 4 && gcr::Sdma0Queue0RbCntl::kF32WptrPollEnable.take(cntl) == 1);
  CHECK(q[m::kSdmaxRlcxRbBase] == lo(p.queue_va >> 8) && q[m::kSdmaxRlcxRbBaseHi] == hi(p.queue_va >> 8));
  CHECK(q[m::kSdmaxRlcxCsaAddrLo] == lo(p.csa_va) && q[m::kSdmaxRlcxCsaAddrHi] == hi(p.csa_va));
  CHECK(q[m::kSdmaxRlcxF32Dbg0] == lo(p.fence_address) && q[m::kSdmaxRlcxF32Dbg1] == hi(p.fence_address));
  CHECK(q[m::kSdmaxRlcxIbCntl] == 0x00000101 && q[m::kSdmaxRlcxDoorbellOffset] == 0x0812u << 2);
  CHECK(q[m::kSdmaxRlcxRbWptrPollAddrLo] == lo(p.wptr_va) && q[m::kSdmaxRlcxRbRptrAddrLo] == lo(p.rptr_va));
}

void test_refusals() {
  auto refused = [](const UserqMqdProperties& p, uint32_t dwords = 512) {
    Mqd q(dwords);
    return userq_build_mqd(p, UserqRegisterDefaults{}, q.bytes()) == uq::kEinval && q.untouched();
  };
  UserqMqdProperties p = gfx_props();
  { UserqMqdProperties b = p; b.ip_type = 3; CHECK(refused(b)); }
  { UserqMqdProperties b = p; b.queue_bytes = 3 * 4096; CHECK(refused(b)); }          // not a power of two
  { UserqMqdProperties b = p; b.queue_bytes = 1ull << 32; CHECK(refused(b)); }        // beyond the size field and 32 bits
  { UserqMqdProperties b = p; b.queue_bytes = 0; CHECK(refused(b)); }
  { UserqMqdProperties b = p; b.queue_va += 0x80; CHECK(refused(b)); }                // ring not 256-byte aligned
  { UserqMqdProperties b = p; b.shadow_va += 0x40; CHECK(refused(b)); }               // shadow 256
  { UserqMqdProperties b = p; b.csa_va += 4; CHECK(refused(b)); }                     // CSA 256
  { UserqMqdProperties b = p; b.rptr_va += 2; CHECK(refused(b)); }
  { UserqMqdProperties b = p; b.mqd_gpu_address += 2; CHECK(refused(b)); }
  { UserqMqdProperties b = p; b.fence_address = 1ull << 48; CHECK(refused(b)); }      // beyond 48 bits
  { UserqMqdProperties b = p; b.doorbell_index = 1u << 26; CHECK(refused(b)); }
  CHECK(refused(p, 511));                                                             // a short MQD
  {
    Mqd q(513);
    CHECK(userq_build_mqd(p, UserqRegisterDefaults{}, q.bytes().subview(1, 2048)) == uq::kEinval && q.untouched());   // misaligned
  }
  UserqMqdProperties c = p;
  c.ip_type = uq::kIpCompute;
  c.eop_va = 0x0000'1234'6100'0000ull;
  { UserqMqdProperties b = c; b.eop_va += 0x10; CHECK(refused(b)); }                   // EOP 256
  { UserqMqdProperties b = c; b.wptr_va += 4; CHECK(refused(b)); }                     // compute write pointer 8
  UserqMqdProperties s = p;
  s.ip_type = uq::kIpDma;
  s.csa_va = 0x0000'1234'6200'0020ull;
  { UserqMqdProperties b = s; b.csa_va += 2; CHECK(refused(b, 128)); }                 // SDMA CSA 4
  { UserqMqdProperties b = s; b.queue_bytes = 16; CHECK(refused(b, 128)); }
  CHECK(refused(s, 127));
}

// --- the pool over the kernel memory ------------------------------------------------------------------------------------------------------

struct MemoryRig {
  MemoryRig() {
    KernelMemoryConfig c;
    c.layout.vram_start = kVramMc;
    c.layout.vram_end = kVramMc + kVramBytes - 1;
    c.layout.gart_start = kGartStart;
    c.layout.gart_bytes = kGartBytes;
    c.layout.gart_end = kGartStart + kGartBytes - 1;
    c.vram.fb_base = kVramMc;
    c.vram.vram_bytes = kVramBytes;
    c.vram_cpu = ByteView(vram.data(), vram.size());
    CHECK(memory.init(c) == MemoryStatus::kOk);
  }
  DmaArena arena{96ull << 20};
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVisible, 0xAA);
  AmdNavi3xMemory memory{arena};
};

bool zero(ConstByteView v) {
  for (uint8_t b : v) {
    if (b != 0) return false;
  }
  return true;
}

void test_pool() {
  MemoryRig r;
  const uint32_t base_buffers = r.memory.buffers();
  {
    AmdNavi3xUserqPool pool(r.memory);
    amd_core::UserqBuffer a, b, c;
    CHECK(!pool.allocate(0, &a) && !pool.allocate(64 * 4096 + 1, &a) && pool.chunks() == 0);
    CHECK(pool.allocate(4096 + 32, &a) && a.cpu.size() == 8192 && zero(a.cpu) && (a.gpu_address & 0xFFF) == 0);
    CHECK(pool.chunks() == 1 && pool.pages_used() == 2 && r.memory.buffers() == base_buffers + 1);
    CHECK(pool.allocate(4096, &b) && b.gpu_address == a.gpu_address + 8192);
    // Reused pages come back zeroed.
    a.cpu.fill(0x5A);
    pool.free(a);
    CHECK(pool.pages_used() == 1);
    CHECK(pool.allocate(4096, &c) && c.gpu_address == a.gpu_address && zero(c.cpu));
    // A whole chunk does not fit next to them: a second chunk.
    amd_core::UserqBuffer big;
    CHECK(pool.allocate(64 * 4096, &big) && pool.chunks() == 2 && big.cpu.size() == 64 * 4096);
    // Stray frees: a handle of no shape, a run not taken, a different address, twice.
    amd_core::UserqBuffer stray = c;
    stray.handle = 0;
    pool.free(stray);
    stray = c;
    stray.gpu_address += 4096;
    pool.free(stray);
    pool.free(c);
    pool.free(c);
    CHECK(pool.stray_frees() == 3 && pool.pages_used() == 65);
    // The emptied second chunk goes back to the kernel memory.
    pool.free(big);
    CHECK(pool.chunks() == 1 && r.memory.buffers() == base_buffers + 1);
    pool.free(b);
    CHECK(pool.chunks() == 0 && pool.pages_used() == 0 && r.memory.buffers() == base_buffers);
    // Exhaustion: every chunk full.
    std::vector<amd_core::UserqBuffer> all;
    amd_core::UserqBuffer x;
    while (pool.allocate(16 * 4096, &x)) all.push_back(x);
    CHECK(all.size() == 4 * AmdNavi3xUserqPool::kMaxChunks && pool.chunks() == AmdNavi3xUserqPool::kMaxChunks);
    for (const auto& y : all) pool.free(y);
    CHECK(pool.chunks() == 0);
    // The kernel memory refusing a chunk.
    r.arena.fail_after(0, true);
    CHECK(!pool.allocate(4096, &x) && pool.chunks() == 0);
    r.arena.clear_failures();
    CHECK(pool.allocate(4096, &x));
  }
  // The destructor gave the chunk back.
  CHECK(r.memory.buffers() == base_buffers);
}

void test_pool_threads() {
  MemoryRig r;
  AmdNavi3xUserqPool pool(r.memory);
  std::atomic<int> overlaps{0}, failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 300; ++i) {
        amd_core::UserqBuffer a;
        if (!pool.allocate(4096 * (1 + (i + t) % 3), &a)) {
          ++failures;
          continue;
        }
        // Each thread stamps its pages and checks them before giving them back: an overlap would show another stamp.
        if (!zero(a.cpu)) ++overlaps;
        a.cpu.fill(static_cast<uint8_t>(0x10 + t));
        std::this_thread::yield();
        for (uint8_t v : a.cpu) {
          if (v != 0x10 + t) {
            ++overlaps;
            break;
          }
        }
        pool.free(a);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(overlaps == 0 && failures == 0 && pool.pages_used() == 0 && pool.chunks() == 0 && pool.stray_frees() == 0);
}

// --- the device under AmdCoreUserqManager -------------------------------------------------------------------------------------------------

constexpr uint64_t kMesWbGpu = 0x100000, kMesRingGpu = 0x200000;
constexpr uint32_t kMesSlot = 0x16, kMesWords = 1024;
constexpr uint32_t kDoorbellHandle = 7, kDoorbellFirstSlot = 0x1000;

// AmdgpuCore's MES model behind a real AmdCoreMes (as AmdCoreUserqManagerTest does).
struct MesRig {
  MesRig() {
    CHECK(ring.init() == amd_core::RingError::kNone);
    // The timeline over the slot the ring's init() took.
    fences = std::make_unique<amd_core::AmdCoreFences>(wb, ring.fence_slot(), amd_core::ring_defaults(amd_core::RingType::kMes).hw_submissions,
                                                      time);
    config.generation = amd_core::MesGeneration::kMes11;
    config.version_word = 0x2000 | 0x80;
    mes = std::make_unique<amd_core::AmdCoreMes>(ring, *fences, config);
    fake.map(kMesWbGpu, wb_memory.data(), wb_memory.size());
    fake.map(kMesRingGpu, ring_memory.data(), ring_memory.size());
    fake.attach_ring(kMesRingGpu, kMesWords, ring.slot_address(ring.rptr_slot()));
    doorbells.define(kMesSlot * 4).width(8).on_write([this](uint64_t value) { fake.doorbell(value); });
  }
  static amd_core::RingConfig ring_config() {
    amd_core::RingConfig c;
    c.type = amd_core::RingType::kMes;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = kMesSlot;
    c.doorbell_64 = true;
    return c;
  }
  size_t frames_of(uint32_t opcode) const {
    size_t n = 0;
    for (const auto& f : fake.frames) n += f.opcode == opcode;
    return n;
  }
  drivertest::RegisterModel bar{"mmio", 0x40000 * 4};
  drivertest::RegisterModel doorbells{"doorbell", 0x1000};
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio{bar, time};
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ring_memory = std::vector<uint32_t>(kMesWords, 0);
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kMesWbGpu};
  FakeAmdCoreMes fake{bar, false};
  amd_core::AmdCoreRing ring{ring_config(), ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kMesRingGpu, wb, mmio, &doorbells};
  std::unique_ptr<amd_core::AmdCoreFences> fences;
  amd_core::AmdCoreMes::Config config;
  std::unique_ptr<amd_core::AmdCoreMes> mes;
};

struct Space final : amd_core::IUserqAddressSpace {
  bool covered(uint64_t first, uint64_t last) override { return first >= 0x10'0000 && last < 0x80'0000; }
  uint64_t fold(uint64_t va) const override { return va & 0x0000'FFFF'FFFF'FFFFull; }
};

// The render-node file's process half over the device half of the unit.
struct Process final : AmdNavi3xUserqPlatform {
  explicit Process(AmdNavi3xUserqDevice& d) : AmdNavi3xUserqPlatform(d) {}
  amd_core::IUserqAddressSpace& address_space() override { return space; }
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (address != 0x70'0000 || out.size() != 8) return false;
    for (uint32_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(kEop >> (8 * i));
    return true;
  }
  int read_wptr(uint64_t, uint64_t* value) override {
    *value = wptr;
    return 0;
  }
  bool pin_doorbell(uint32_t handle, uint64_t* bytes, uint32_t* first) override {
    if (handle != kDoorbellHandle) return false;
    ++pins;
    *bytes = 4096;
    *first = kDoorbellFirstSlot;
    return true;
  }
  void unpin_doorbell(uint32_t) override { --pins; }
  int map_wptr(uint64_t wptr_va, uint64_t* mc, uint64_t* handle) override {
    *mc = 0x0000'7FFF'0300'0000ull + (wptr_va & 0xFFF);
    *handle = 1;
    ++maps;
    return 0;
  }
  void unmap_wptr(uint64_t) override { --maps; }
  static constexpr uint64_t kEop = 0x50'0000;
  Space space;
  uint64_t wptr = 0;
  int pins = 0, maps = 0;
};

amd_core::UserqIn compute_request() {
  amd_core::UserqIn in;
  in.op = uq::kOpCreate;
  in.ip_type = uq::kIpCompute;
  in.doorbell_handle = kDoorbellHandle;
  in.doorbell_offset = 4;
  in.queue_va = 0x10'0000;
  in.queue_size = 0x1'0000;
  in.rptr_va = 0x60'0000;
  in.wptr_va = 0x60'0008;
  in.mqd = 0x70'0000;
  in.mqd_size = uq::kMqdComputeBytes;
  return in;
}

struct DeviceRig {
  DeviceRig() : device(r.arena, r.memory, m.mes.get(), m.time, UserqDeviceConfig{}) {}
  MemoryRig r;
  MesRig m;
  AmdNavi3xUserqDevice device;
};

void test_device_init() {
  DeviceRig d;
  CHECK(!d.device.ready() && d.device.seq64() == nullptr);
  const uint32_t buffers = d.r.memory.buffers();
  UserqRegisterDefaults defaults;
  defaults.sdma_ib_cntl = 0x101;
  CHECK(d.device.init(defaults) == UserqDeviceStatus::kOk && d.device.ready());
  CHECK(d.device.init(defaults) == UserqDeviceStatus::kBusy);
  CHECK(d.device.seq64() != nullptr && d.device.seq64()->valid() && d.r.memory.buffers() == buffers + 1);
  CHECK(d.device.seq64_gpu_address() >= kGartStart && d.device.defaults().sdma_ib_cntl == 0x101);
  // The seq64 area sits at the reserved VA of a 48-bit VM.
  CHECK(d.device.seq64()->va_of(0) == amd_core::reserved_va(48).seq64_start);
  CHECK(d.device.fini() == UserqDeviceStatus::kOk && !d.device.ready() && d.r.memory.buffers() == buffers);
  // Without kernel memory, or with no room for the area.
  MemoryRig empty;
  empty.memory.fini();
  MesRig m;
  AmdNavi3xUserqDevice none(empty.arena, empty.memory, m.mes.get(), m.time, UserqDeviceConfig{});
  CHECK(none.init(defaults) == UserqDeviceStatus::kNotReady);
  d.r.arena.fail_after(0, true);
  CHECK(d.device.init(defaults) == UserqDeviceStatus::kNoMemory && !d.device.ready() && d.r.memory.buffers() == buffers);
  d.r.arena.clear_failures();
  // The objects' allocations failing (heap): nothing kept.
  for (uint32_t n = 0; n < 2; ++n) {
    d.r.arena.fail_after(n, false);
    const UserqDeviceStatus s = d.device.init(defaults);
    d.r.arena.clear_failures();
    if (s == UserqDeviceStatus::kOk) {
      CHECK(d.device.fini() == UserqDeviceStatus::kOk);
    } else {
      CHECK(s == UserqDeviceStatus::kNoMemory && !d.device.ready() && d.r.memory.buffers() == buffers);
    }
  }
}

void test_end_to_end() {
  DeviceRig d;
  CHECK(d.device.init(UserqRegisterDefaults{}) == UserqDeviceStatus::kOk);
  Process process(d.device);
  amd_core::UserqProcess vm;
  vm.pasid = 0x8003;
  vm.page_table_base = 0x0000'0080'0012'3001ull;
  vm.va_end_pages = (1ull << 36) - 1;
  amd_core::AmdCoreUserqManager::Config config;
  config.timeouts_us[uq::kIpCompute] = 5000;
  const size_t adds = d.m.frames_of(d.m.mes->layout().op_add_queue);
  {
    amd_core::AmdCoreUserqManager manager(d.r.arena, d.device.core(), process, d.device.mes(), vm, config);
    uint32_t id = 0;
    const int created = manager.create(compute_request(), false, &id);
    CHECK(created == 0 && id == 1);
    if (created != 0) {
      printf("  create: %d (MES model: %s, %zu frames)\n", created, d.m.fake.error.c_str(), d.m.fake.frames.size());
      return;
    }
    const amd_core::AmdCoreUserqQueue* q = manager.queue(id);
    CHECK(q != nullptr && q->doorbell_index() == kDoorbellFirstSlot + 4 * 2);
    // The GC 11 compute MQD in the pool: the ring, the EOP buffer the process gave, the seq64 slot as the fence address.
    CHECK(d.device.pool().pages_used() == 3);   // MQD, process context, gang context
    CHECK(d.m.frames_of(d.m.mes->layout().op_add_queue) == adds + 1);
    const FakeAmdCoreMes::Frame* add = nullptr;
    for (const auto& f : d.m.fake.frames)
      if (f.opcode == d.m.mes->layout().op_add_queue) add = &f;
    CHECK(add != nullptr && add->dword(0x004) == 0x8003 && add->dword(0x048) == q->doorbell_index());
    CHECK(q->fence_slot().gpu_address == d.device.seq64_gpu_address() + 8ull * q->fence_slot().index);
    // USERQ_SIGNAL, then the CP writes the read pointer into the slot and raises the end-of-pipe interrupt with the doorbell.
    process.wptr = 0x40;
    amd_core::AmdFenceRef fence;
    uint64_t target = 0;
    CHECK(manager.signal(id, &fence, &target) == 0 && target == 0x40 && fence && !fence->signaled());
    ArrayView<uint64_t> slots;
    CHECK(d.device.seq64_cpu().try_cast<uint64_t>(&slots));
    const uint32_t slot = q->fence_slot().index;
    d.device.user_end_of_pipe(q->doorbell_index());
    CHECK(!fence->signaled() && d.device.signalled_fences() == 0);   // the slot has not reached the write pointer yet
    CHECK(d.device.check_watchdog() == 0 && !d.device.reset_requested());
    slots[slot] = 0x40;
    d.device.user_end_of_pipe(q->doorbell_index());
    CHECK(fence->signaled() && fence->error() == 0 && d.device.signalled_fences() == 1);
    d.device.user_end_of_pipe(0x7777);
    CHECK(d.device.unknown_doorbells() == 1);
    // A second fence the queue never reaches: the watchdog asks for the full reset after the compute time-out.
    process.wptr = 0x80;
    amd_core::AmdFenceRef late;
    CHECK(manager.signal(id, &late, &target) == 0 && target == 0x80);
    d.m.time.advance(4000);
    CHECK(d.device.check_watchdog() == 0 && !d.device.reset_requested());
    d.m.time.advance(2000);
    CHECK(d.device.check_watchdog() == 1 && d.device.reset_requested() && d.device.last_hung_queue() == q->global_id());
    CHECK(d.device.take_reset_request() && !d.device.reset_requested() && !d.device.take_reset_request());
    slots[slot] = 0x80;
    d.device.user_sdma_fence(q->doorbell_index());
    CHECK(late->signaled() && d.device.signalled_fences() == 2);
    // fini() refuses while the queue is registered.
    CHECK(d.device.fini() == UserqDeviceStatus::kBusy && d.device.ready());
  }
  // The manager freed its queue (REMOVE_QUEUE) and everything went back to the pool.
  CHECK(d.m.frames_of(d.m.mes->layout().op_remove_queue) == 1);
  CHECK(d.device.pool().pages_used() == 0 && process.pins == 0 && process.maps == 0 && d.device.core().registered() == 0);
  CHECK(d.device.fini() == UserqDeviceStatus::kOk);
}

// No MES, a recovery holding MES traffic off, and a MES that stops answering.
void test_mes_control() {
  DeviceRig d;
  CHECK(d.device.init(UserqRegisterDefaults{}) == UserqDeviceStatus::kOk);
  Process process(d.device);
  amd_core::UserqProcess vm;
  vm.pasid = 0x8004;
  amd_core::AmdCoreUserqManager::Config config;
  amd_core::AmdCoreUserqManager manager(d.r.arena, d.device.core(), process, d.device.mes(), vm, config);
  uint32_t id = 0;
  // Without a MES: ENODEV, the queue's pages back (the process context stays with the process).
  d.device.set_mes(nullptr);
  CHECK(!d.device.has_mes());
  CHECK(manager.create(compute_request(), false, &id) == uq::kEnodev && manager.count() == 0);
  CHECK(d.device.pool().pages_used() == 1 && process.pins == 0 && process.maps == 0 && d.device.core().registered() == 0);
  d.device.set_mes(d.m.mes.get());
  CHECK(manager.create(compute_request(), false, &id) == 0 && manager.count() == 1);

  // A recovery holds MES traffic: a free from another thread waits until resume_mes() hands over the MES.
  d.device.pause_mes();
  std::atomic<bool> done{false};
  std::atomic<int> result{1};
  std::thread freer([&] {
    result = manager.free(id);
    done = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CHECK(!done);
  const size_t removes = d.m.frames_of(d.m.mes->layout().op_remove_queue);
  d.device.resume_mes(d.m.mes.get());
  freer.join();
  CHECK(done && result == 0 && d.m.frames_of(d.m.mes->layout().op_remove_queue) == removes + 1 && manager.count() == 0);

  // A MES that stops answering: the removal fails and asks for the full reset.
  CHECK(manager.create(compute_request(), false, &id) == 0);
  d.m.fake.hung = true;
  CHECK(manager.free(id) != 0 && d.device.reset_requested());
  CHECK(d.device.take_reset_request());
  d.m.fake.hung = false;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);   // the lines before a sanitizer stop are kept
  test_sizes();
  test_gfx_mqd();
  test_compute_mqd();
  test_sdma_mqd();
  test_refusals();
  test_pool();
  test_pool_threads();
  test_device_init();
  test_end_to_end();
  test_mes_control();
  if (g_failed) {
    printf("AmdNavi3xUserqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xUserqTest: all passed\n");
  return 0;
}
