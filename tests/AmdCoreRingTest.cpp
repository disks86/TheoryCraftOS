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

// Host test of the amdgpu core's kernel rings (AmdgpuCore.md 6.8, 6.9, 9.7, 10.1, 10.2, 10.4, 10.6, 10.10): the write-back allocator
// (also from several threads), ring sizes and defaults, reservation, padding per engine, commit through a 64-bit doorbell, a 32-bit
// doorbell and the write-pointer registers, wrap-around, the fence sequence with its slot limit, 32-bit wrap and forced completion, the
// HDP rules, the ring VM flush, the submission frame (its exact size, and run by a model command processor), the ring and IB tests
// (passing, a hung engine, a fence that never comes, a wrong value), and the KIQ register paths with their time-outs.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdCoreCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreCp;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x100000, kRingGpu = 0x200000, kIbGpu = 0x300000, kScratchGpu = 0x400000;
constexpr uint32_t kScratchReg = 0xC040;      // SCRATCH_REG0 with a GC segment 1 base of 0xA000
constexpr uint32_t kDoorbellSlot = 0x10;

IpVersion v(uint8_t major, uint8_t minor, uint8_t rev = 0) { return IpVersion{major, minor, rev, 0, 0}; }

// One device: register BAR, doorbell BAR, write-back page, a ring, an IB and a scratch page, and the model CP wired to the doorbell.
struct Bench {
  drivertest::RegisterModel bar{"mmio", 0x40000 * 4};
  drivertest::RegisterModel doorbells{"doorbell", 0x1000};
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio{bar, time};
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ring_memory;
  std::vector<uint32_t> ib_memory = std::vector<uint32_t>(64, 0);
  std::vector<uint32_t> scratch = std::vector<uint32_t>(64, 0);
  AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu};
  FakeAmdCoreCp cp{bar};

  explicit Bench(uint32_t ring_words) : ring_memory(ring_words, 0) {
    cp.map(kWbGpu, wb_memory.data(), wb_memory.size());
    cp.map(kRingGpu, ring_memory.data(), ring_memory.size());
    cp.map(kIbGpu, ib_memory.data(), ib_memory.size());
    cp.map(kScratchGpu, scratch.data(), scratch.size());
    doorbells.define(kDoorbellSlot * 4).width(8).on_write([this](uint64_t value) { cp.doorbell(value); });
    doorbells.define(0x20 * 4).on_write([this](uint64_t value) { cp.doorbell(value); });
  }
  ArrayView<uint32_t> ring_view() { return ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()); }
};

RingConfig doorbell_config(RingType type, bool wide = true) {
  RingConfig c;
  c.type = type;
  c.wptr_64 = wide;
  c.use_doorbell = true;
  c.doorbell_slot = wide ? kDoorbellSlot : 0x20;
  c.doorbell_64 = wide;
  return c;
}

void test_writeback() {
  std::vector<uint32_t> memory(AmdCoreWriteback::kWords);
  AmdCoreWriteback wb(ArrayView<uint32_t>(memory.data(), memory.size()), 0x10000);
  CHECK(wb.valid());
  std::vector<uint32_t> got;
  for (uint32_t i = 0; i < AmdCoreWriteback::kSlots; ++i) {
    const Optional<uint32_t> slot = wb.allocate();
    CHECK(slot.has_value());
    if (slot) got.push_back(slot.value());
  }
  CHECK(got.size() == 1024 && got[0] == 0 && got[1] == 8 && got[1023] == 1023 * 8);
  CHECK(!wb.allocate().has_value() && wb.used() == 1024);
  wb.free(8 * 7);
  wb.free(8 * 7 + 1);   // not a slot: ignored
  wb.free(8 * 5000);    // out of range: ignored
  CHECK(wb.used() == 1023 && wb.allocate().value() == 56);
  CHECK(wb.gpu_address(56) == 0x10000 + 224);
  wb.write64(16, 0x1122334455667788ull);
  CHECK(wb.read(16) == 0x55667788u && wb.read(17) == 0x11223344u && wb.read64(16) == 0x1122334455667788ull);
  CHECK(wb.read(AmdCoreWriteback::kWords) == 0);   // outside: reads 0
  std::vector<uint32_t> small(100);
  AmdCoreWriteback bad(ArrayView<uint32_t>(small.data(), small.size()), 0x10000);
  CHECK(!bad.valid() && !bad.allocate().has_value());

  // Several threads allocate and free: every slot is handed to exactly one thread at a time.
  std::vector<uint32_t> m2(AmdCoreWriteback::kWords);
  AmdCoreWriteback shared(ArrayView<uint32_t>(m2.data(), m2.size()), 0);
  std::vector<std::vector<uint32_t>> per_thread(4);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t]() {
      for (int round = 0; round < 2000; ++round) {
        const Optional<uint32_t> s = shared.allocate();
        if (!s) continue;
        shared.write(s.value(), static_cast<uint32_t>(t + 1));
        if (shared.read(s.value()) != static_cast<uint32_t>(t + 1)) per_thread[t].push_back(s.value());   // someone else had it
        if (round % 3 != 0) shared.free(s.value());
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (auto& bad_slots : per_thread) CHECK(bad_slots.empty());
  CHECK(shared.used() <= 1024);
}

void test_defaults() {
  CHECK(ring_defaults(RingType::kGfx).align_words == 256 && ring_defaults(RingType::kGfx).max_ibs == 192);
  CHECK(ring_defaults(RingType::kCompute).max_ibs == 125 && ring_defaults(RingType::kKiq).hw_submissions == 256);
  CHECK(ring_defaults(RingType::kSdma).align_words == 16 && ring_defaults(RingType::kSdma).pointers_in_bytes);
  CHECK(ring_defaults(RingType::kSdmaPage).hw_submissions == 256 && ring_defaults(RingType::kMes).hw_submissions == 8);
  CHECK(ring_defaults(RingType::kMes).align_words == 2 && ring_defaults(RingType::kJpeg).max_ibs == 16);
  CHECK(ring_defaults(RingType::kVideo).max_ibs == 49 && ring_defaults(RingType::kVideo).align_words == 0);
  CHECK(ring_size_words(256, 2).value() == 512);     // 2048 bytes
  CHECK(ring_size_words(300, 2).value() == 1024);    // 2400 bytes -> 4096
  CHECK(!ring_size_words(0, 2).has_value() && !ring_size_words(0x10000000, 256).has_value());
  JobTimeouts t;
  CHECK(job_timeout_ms(t, RingType::kGfx).value() == 2000 && job_timeout_ms(t, RingType::kSdma).value() == 2000);
  t.compute_ms = -1;
  t.video_ms = 10000;
  CHECK(!job_timeout_ms(t, RingType::kCompute).has_value() && job_timeout_ms(t, RingType::kJpeg).value() == 10000);
  CHECK(ib_test_timeout_ms(RingType::kGfx, false, false, false) == 1000 && ib_test_timeout_ms(RingType::kSdma, true, false, false) == 2000);
  CHECK(ib_test_timeout_ms(RingType::kCompute, true, true, true) == 8000 && ib_test_timeout_ms(RingType::kVideo, false, false, true) == 8000);
  CHECK(ib_test_timeout_ms(RingType::kJpeg, true, false, false) == 1000);
}

void test_ring_pm4() {
  Bench b(512);
  AmdCoreRing ring(doorbell_config(RingType::kGfx), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring.init() == RingError::kNone && ring.ready());
  CHECK(b.wb.used() == 5 && b.wb.read(ring.cond_exec_slot()) == 1 && ring.size_words() == 512 && ring.align_words() == 256);
  b.cp.attach_ring(FakeAmdCoreCp::Engine::kPm4, kRingGpu, 512, ring.slot_address(ring.rptr_slot()));
  CHECK(ring.free_words() == 511);
  // Three words, padded to 256 with one-word NOPs, published through the 64-bit doorbell and the shadow.
  uint32_t start = 0;
  CHECK(ring.begin(3, &start) == RingError::kNone && start == 0);
  AmdCorePm4Writer w(ring.words(), start, 3, CpGeneration::kGfx11);
  w.set_register(pm4::RegisterSpace::kUconfig, kScratchReg, 0x1234);
  ring.commit(w.written());
  CHECK(ring.write_pointer() == 256 && b.ring_memory[3] == pm4::kPaddingNop && b.ring_memory[255] == pm4::kPaddingNop);
  CHECK(b.wb.read64(ring.wptr_slot()) == 256 && b.doorbells.writes_to(kDoorbellSlot * 4).back() == 256);
  CHECK(b.bar.peek(uint64_t{kScratchReg} * 4) == 0x1234 && ring.read_position() == 256 && b.cp.error.empty());
  // A reservation larger than the free space (with its padding) is refused; undo publishes nothing.
  CHECK(ring.begin(300, &start) == RingError::kNoRoom);
  CHECK(ring.begin(10, &start) == RingError::kNone && start == 256);
  ring.undo();
  CHECK(ring.write_pointer() == 256);
  // Wrap-around: the next job starts at 256, the one after at 0 again.
  for (int i = 0; i < 2; ++i) {
    CHECK(ring.begin(5, &start) == RingError::kNone);
    AmdCorePm4Writer x(ring.words(), start, 5, CpGeneration::kGfx11);
    x.write_register(kScratchReg, 0x100 + i);
    ring.commit(x.written());
  }
  CHECK(ring.write_pointer() == 768 && ring.position() == 256 && b.bar.peek(uint64_t{kScratchReg} * 4) == 0x101);
  // A commit longer than the reservation is cut to it.
  CHECK(ring.begin(2, &start) == RingError::kNone);
  ring.commit(10);
  CHECK(ring.write_pointer() == 1024);
  // Bad configurations.
  std::vector<uint32_t> odd(384);
  AmdCoreRing bad(doorbell_config(RingType::kGfx), ArrayView<uint32_t>(odd.data(), odd.size()), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(bad.init() == RingError::kBadConfig);
  AmdCoreRing nodoorbell(doorbell_config(RingType::kGfx), b.ring_view(), kRingGpu, b.wb, b.mmio, nullptr);
  CHECK(nodoorbell.init() == RingError::kBadConfig);
  RingConfig odd_slot = doorbell_config(RingType::kGfx);
  odd_slot.doorbell_slot = 0x0B;   // a 64-bit doorbell at an odd 32-bit slot would be a misaligned 8-byte write
  AmdCoreRing misaligned(odd_slot, b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(misaligned.init() == RingError::kBadConfig);
  AmdCoreRing unaligned(doorbell_config(RingType::kGfx), b.ring_view(), kRingGpu + 0x100, b.wb, b.mmio, &b.doorbells);
  CHECK(unaligned.init() == RingError::kBadConfig && unaligned.begin(1, &start) == RingError::kNotReady);
  RingConfig video = doorbell_config(RingType::kVideo);
  video.align_words = 16;
  AmdCoreRing v16(video, b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(v16.init() == RingError::kBadConfig);   // the document gives no granule for video rings
}

void test_ring_slots_released() {
  Bench b(64);
  {
    AmdCoreRing ring(doorbell_config(RingType::kMes), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
    CHECK(ring.init() == RingError::kNone && b.wb.used() == 5);
    CHECK(ring.init() == RingError::kNone && b.wb.used() == 5);   // init again: the old slots are given back first
    // MES: padding to 2 words with zeros.
    uint32_t start = 0;
    b.ring_memory[1] = 0x77;
    CHECK(ring.begin(1, &start) == RingError::kNone);
    b.ring_memory[0] = 0xAA;
    ring.commit(1);
    CHECK(ring.write_pointer() == 2 && b.ring_memory[1] == 0);
  }
  CHECK(b.wb.used() == 0);
  // Not enough write-back slots: init fails and keeps none.
  std::vector<uint32_t> held;
  while (true) {
    const Optional<uint32_t> s = b.wb.allocate();
    if (!s) break;
    held.push_back(s.value());
  }
  for (int i = 0; i < 3; ++i) {
    b.wb.free(held.back());
    held.pop_back();
  }
  AmdCoreRing ring(doorbell_config(RingType::kMes), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring.init() == RingError::kNoWriteback && b.wb.used() == 1021 && !ring.ready());
}

void test_ring_sdma_and_registers() {
  Bench b(256);
  // SDMA with a 32-bit doorbell: pointers in bytes; padding is one NOP packet.
  AmdCoreRing ring(doorbell_config(RingType::kSdma, false), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring.init() == RingError::kNone);
  b.cp.attach_ring(FakeAmdCoreCp::Engine::kSdma, kRingGpu, 256, ring.slot_address(ring.rptr_slot()));
  uint32_t start = 0;
  CHECK(ring.begin(5, &start) == RingError::kNone);
  AmdCoreSdmaWriter w(ring.words(), start, 5, SdmaVersion::k6);
  const uint32_t value = 0xFEED;
  w.write_linear(kScratchGpu, ArrayView<const uint32_t>(&value, 1));
  ring.commit(w.written());
  CHECK(ring.write_pointer() == 16 && b.ring_memory[5] == (10u << 16) && b.wb.read(ring.wptr_slot()) == 64);
  CHECK(b.doorbells.writes_to(0x20 * 4).back() == 64 && b.scratch[0] == 0xFEED && ring.read_position() == 16 && b.cp.error.empty());
  // Without a doorbell: CP_RB0_WPTR / _HI.
  RingConfig regs;
  regs.type = RingType::kGfx;
  regs.wptr_64 = true;
  regs.wptr_reg = 0x1000;
  regs.wptr_hi_reg = 0x1001;
  std::vector<uint32_t> r2(512);
  AmdCoreRing gfx(regs, ArrayView<uint32_t>(r2.data(), r2.size()), kRingGpu, b.wb, b.mmio, nullptr);
  CHECK(gfx.init() == RingError::kNone);
  CHECK(gfx.begin(1, &start) == RingError::kNone);
  gfx.commit(1);
  CHECK(b.bar.wrote_in_order({{0x1000 * 4, 256}, {0x1001 * 4, 0}}));
}

void test_fences() {
  std::vector<uint32_t> memory(AmdCoreWriteback::kWords);
  AmdCoreWriteback wb(ArrayView<uint32_t>(memory.data(), memory.size()), 0);
  drivertest::FakeDriverTime time;
  AmdCoreFences fences(wb, 64, 2, time);   // 4 slots
  CHECK(fences.valid() && fences.slots() == 4);
  for (uint64_t i = 1; i <= 4; ++i) CHECK(fences.next().value() == i);
  CHECK(!fences.next().has_value());        // job 1 still holds slot 1
  wb.write(64, 2);
  CHECK(fences.process() == 2 && fences.signalled(2) && !fences.signalled(3));
  CHECK(fences.next().value() == 5 && fences.next().value() == 6 && !fences.next().has_value());
  // A value beyond what was emitted (garbage) is not taken.
  wb.write(64, 100);
  CHECK(fences.process() == 2);
  // The poll in wait() sees the slot change.
  time.at(50, [&]() { wb.write(64, 6); });
  CHECK(fences.wait(6, 1000) == hardware::driver::FenceStatus::Done);
  CHECK(fences.wait(7, 0) == hardware::driver::FenceStatus::TimedOut);
  // Forced completion marks the outstanding ones failed.
  CHECK(fences.next().value() == 7 && fences.next().value() == 8);
  fences.force_completion();
  CHECK(fences.signalled(8) && fences.wait(7, 0) == hardware::driver::FenceStatus::Failed);
  AmdCoreFences bad(wb, 64, 3, time);
  CHECK(!bad.valid() && !bad.next().has_value());

  // 32-bit wrap: the engine writes the low half only.
  std::vector<uint32_t> m2(AmdCoreWriteback::kWords);
  AmdCoreWriteback wb2(ArrayView<uint32_t>(m2.data(), m2.size()), 0);
  AmdCoreFences wrap(wb2, 0, 256, time);
  uint64_t last = 0;
  for (uint64_t i = 0; i < 0x1F0; ++i) last = wrap.next().value();
  wb2.write(0, static_cast<uint32_t>(last));
  CHECK(wrap.process() == last);
}

void test_hdp() {
  HdpPlatform p;
  p.hdp = v(6, 0);
  p.nbio = v(4, 3);
  CHECK(hdp_remap_hole_byte(p.nbio, 4096) == 0x7F000 && hdp_remap_hole_byte(v(7, 9), 4096) == 0x1A000);
  CHECK(hdp_remap_hole_byte(v(7, 11), 4096) == 0x44000 && hdp_remap_hole_byte(v(7, 0), 16384) == 0x7C000);
  CHECK(hdp_has_read_cache_invalidate(v(4, 0)) && hdp_has_read_cache_invalidate(v(4, 4, 1)) && !hdp_has_read_cache_invalidate(v(4, 4, 2)));
  CHECK(!hdp_has_read_cache_invalidate(v(4, 4, 0)) && !hdp_has_read_cache_invalidate(v(4, 4, 5)) && hdp_has_read_cache_invalidate(v(5, 0)));
  CHECK(!hdp_has_read_cache_invalidate(v(5, 2)) && !hdp_has_read_cache_invalidate(v(6, 0)) && !hdp_has_read_cache_invalidate(v(7, 0)));
  CHECK(hdp_flush_bit_cp(0, 1).value() == 2 && hdp_flush_bit_cp(1, 0).value() == 4 && hdp_flush_bit_cp(2, 3).value() == 0x200);
  CHECK(!hdp_flush_bit_cp(0, 2).has_value() && !hdp_flush_bit_cp(3, 0).has_value());
  CHECK(hdp_flush_bit_sdma(1).value() == 0x800 && !hdp_flush_bit_sdma(2).has_value());

  HdpRegisters r;
  r.nbio_flush_cntl = 0x34F7;
  r.read_cache_invalidate = 0x0F20 + 0xD1;
  CHECK(hdp_flush_plan(p, r, false).path == HdpPath::kRemap && hdp_flush_plan(p, r, false).reg == 0x7F000 / 4);
  HdpPlatform vf = p;
  vf.virtual_function = true;
  CHECK(hdp_flush_plan(vf, r, false).path == HdpPath::kNbio && hdp_flush_plan(vf, r, false).reg == 0x34F7);
  vf.sriov_runtime = true;
  CHECK(hdp_flush_plan(vf, r, true).path == HdpPath::kKiq && hdp_flush_plan(vf, r, false).path == HdpPath::kNbio);
  HdpPlatform apu = p;
  apu.x86_apu_not_passed_through = true;
  CHECK(hdp_flush_plan(apu, r, false).path == HdpPath::kSkipped);
  HdpPlatform big = p;
  big.cpu_page_bytes = 65536;
  CHECK(hdp_flush_plan(big, r, false).path == HdpPath::kNbio);

  drivertest::RegisterModel bar("mmio", 0x40000 * 4);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(bar, time);
  CHECK(hdp_flush_cpu(mmio, hdp_flush_plan(p, r, false), r));
  CHECK(bar.writes().size() == 1 && bar.writes()[0].offset == 0x7F000 && bar.read_count(fixed_reg::kRccConfigMemsize * 4) == 1);
  CHECK(!hdp_flush_cpu(mmio, hdp_flush_plan(vf, r, true), r));
  CHECK(hdp_flush_cpu(mmio, hdp_flush_plan(apu, r, false), r) && bar.writes().size() == 1);
  hdp_invalidate_cpu(mmio, p, r);                   // HDP 6: nothing
  CHECK(bar.writes().size() == 1);
  HdpPlatform h4 = p;
  h4.hdp = v(4, 0);
  hdp_invalidate_cpu(mmio, h4, r);
  CHECK(bar.writes_to(uint64_t{r.read_cache_invalidate} * 4).size() == 1 && bar.read_count(uint64_t{r.read_cache_invalidate} * 4) == 1);
}

void test_vm_flush_and_job() {
  Bench b(1024);
  constexpr uint32_t kBases[] = {0x1260, 0xA000, 0x1C000};
  AmdCoreVmHub hub(b.mmio, reg::kGfxhub3_0, HubKind::kGfx, kBases);
  RingVmFlush f;
  CHECK(ring_vm_flush_for(hub, 4, 3, FlushType::kLegacy, 0x123456789001ull, false, &f));
  const reg::HubLayout& l = reg::kGfxhub3_0;
  CHECK(f.req_reg == 0x1260 + l.inv_req.offset + 4 && f.ack_reg == 0x1260 + l.inv_ack.offset + 4 && f.sem_reg == 0x1260 + l.inv_sem.offset + 4);
  CHECK(f.base_lo_reg == 0x1260 + l.context0_base_lo.offset + 6 && f.base_hi_reg == f.base_lo_reg + 1);
  CHECK(f.request == invalidate_request(l, 3, FlushType::kLegacy));
  RingVmFlush g;
  CHECK(!ring_vm_flush_for(hub, kInvalidationEngines, 3, FlushType::kLegacy, 0, false, &g));
  CHECK(!ring_vm_flush_for(hub, 4, 16, FlushType::kLegacy, 0, false, &g));
  f.pasid_lut_reg = 0x00F0;
  f.pasid = 0x8001;
  f.pfp_sync = true;
  CHECK(ring_vm_flush_words(f) == 10 + 7 + 2 + 5);
  f.semaphore = true;
  CHECK(ring_vm_flush_words(f) == 7 + 5 + 10 + 7 + 2 + 5);

  // The ACK register reads the VMID's bit, so the CP's write-then-wait passes.
  b.bar.poke(uint64_t{f.ack_reg} * 4, 1u << 3);
  b.bar.poke(uint64_t{f.sem_reg} * 4, 1);
  AmdCoreRing ring(doorbell_config(RingType::kGfx), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring.init() == RingError::kNone);
  b.cp.attach_ring(FakeAmdCoreCp::Engine::kPm4, kRingGpu, 1024, ring.slot_address(ring.rptr_slot()));

  const uint32_t preamble[] = {pm4::kPaddingNop, pm4::kPaddingNop};
  JobIb ibs[2];
  ibs[0].address = kIbGpu;
  ibs[0].size_words = 0;
  ibs[1].address = kIbGpu + 0x40;
  ibs[1].size_words = 0;
  KernelJob job;
  job.pipeline_sync = true;
  job.last_sequence = 0;
  job.vm_flush = true;
  job.vm = f;
  job.vm_fence_sequence = 1;
  job.preamble = preamble;
  job.cond_exec = true;
  job.hdp_flush = true;
  job.hdp_request_reg = 0x5106;
  job.hdp_done_reg = 0x5107;
  job.hdp_bit = 1;
  job.context_control = true;
  job.context_switch = true;
  job.frame_control = true;
  job.ibs = ibs;
  job.hdp_invalidate = true;
  job.hdp_invalidate_reg = 0x0FF1;
  job.user_fence = true;
  job.user_fence_address = kScratchGpu + 8;
  job.user_fence_value = 0xAABBCCDD00112233ull;
  job.sequence = 2;
  job.switch_buffer = true;
  b.bar.poke(0x5107 * 4, 1);   // GPU_HDP_FLUSH_DONE answers
  const uint32_t words = kernel_job_words(job);
  CHECK(words == 7 + ring_vm_flush_words(f) + 8 + 2 + 5 + 7 + 3 + 4 + 8 + 5 + 8 + 8 + 2);
  uint32_t start = 0;
  CHECK(ring.begin(words, &start) == RingError::kNone);
  AmdCorePm4Writer w(ring.words(), start, words, CpGeneration::kGfx11);
  emit_kernel_job(w, job, ring.slot_address(ring.fence_slot()), ring.slot_address(ring.cond_exec_slot()));
  CHECK(w.ok() && w.written() == words);
  ring.commit(w.written());
  CHECK(b.cp.error.empty());
  const std::vector<std::string> order = {"WAIT_REG_MEM", "WAIT_REG_MEM", "WRITE_DATA", "WRITE_DATA", "WAIT_REG_MEM", "WRITE_DATA", "PFP_SYNC_ME",
                                          "WRITE_DATA", "RELEASE_MEM", "COND_EXEC", "WAIT_REG_MEM", "CONTEXT_CONTROL", "FRAME_CONTROL",
                                          "INDIRECT_BUFFER", "INDIRECT_BUFFER", "FRAME_CONTROL", "WRITE_DATA", "RELEASE_MEM", "RELEASE_MEM",
                                          "SWITCH_BUFFER"};
  CHECK(b.cp.seen == order);
  CHECK(b.cp.waits_failed.empty());
  CHECK(b.bar.peek(uint64_t{f.base_lo_reg} * 4) == 0x56789001u && b.bar.peek(uint64_t{f.base_hi_reg} * 4) == 0x1234);
  CHECK(b.bar.peek(uint64_t{f.req_reg} * 4) == f.request && b.bar.peek(uint64_t{f.sem_reg} * 4) == 0 && b.bar.peek(0x00F0 * 4) == 0x8001);
  CHECK(b.bar.peek(0x5106 * 4) == 1 && b.bar.peek(0x0FF1 * 4) == 1);
  CHECK(b.scratch[2] == 0x00112233u && b.scratch[3] == 0xAABBCCDDu && b.wb.read(ring.fence_slot()) == 2);
  // The COND_EXEC skip count covers everything up to the ring fence's end.
  const std::vector<uint32_t>& cond = b.cp.bodies[9];
  CHECK(cond.size() == 4 && cond[3] == 7 + 3 + 2 + 8 + 2 + 5 + 8 + 8);
  // The PM4 packets of a VM flush on a GFX ring go through the PFP; the wait on the fence slot too.
  CHECK((b.cp.bodies[0][0] >> 8 & 1) == 1 && (b.cp.bodies[2][0] >> 30) == 1);

  // A compute job: GDS reset first, compute IB control words, no GFX-only packets.
  KernelJob cj;
  cj.compute = true;
  cj.reset_gds_max_wave = true;
  cj.gds_max_wave_reg = 0x2E00;
  cj.gds_max_wave_value = 0x7FF;
  cj.context_control = true;   // ignored on compute
  cj.ibs = ArrayView<const JobIb>(ibs, 1);
  cj.sequence = 3;
  const uint32_t cw = kernel_job_words(cj);
  CHECK(cw == 5 + 4 + 8);
  CHECK(ring.begin(cw, &start) == RingError::kNone);
  AmdCorePm4Writer c(ring.words(), start, cw, CpGeneration::kGfx11);
  emit_kernel_job(c, cj, ring.slot_address(ring.fence_slot()), 0);
  CHECK(c.ok() && c.written() == cw);
  ring.commit(c.written());
  CHECK(b.bar.peek(0x2E00 * 4) == 0x7FF && ((b.cp.bodies.back()[1] >> 24) & 3) == 2 && b.wb.read(ring.fence_slot()) == 3);

  // SDMA VM flush: base writes, invalidation packet; refused on SDMA 4.
  std::vector<uint32_t> sb(64);
  AmdCoreSdmaWriter s(ArrayView<uint32_t>(sb.data(), sb.size()), SdmaVersion::k6);
  RingVmFlush sf = f;
  sf.semaphore = false;
  sf.pasid_lut_reg = kNoRegister;
  emit_ring_vm_flush(s, sf);
  CHECK(s.ok() && s.written() == 3 + 3 + 4 && (sb[6] & 0xFFFF) == 0x0408 && ((sb[6] >> 16) & 0x1F) == 4);
  AmdCoreSdmaWriter s4(ArrayView<uint32_t>(sb.data(), sb.size()), SdmaVersion::k4);
  emit_ring_vm_flush(s4, sf);
  CHECK(!s4.ok());
  RingVmFlush bad = f;
  bad.vmid = 16;
  AmdCorePm4Writer bw(ArrayView<uint32_t>(sb.data(), sb.size()), CpGeneration::kGfx11);
  emit_ring_vm_flush(bw, bad, true);
  CHECK(!bw.ok() && bw.written() == 0);
}

void test_ring_and_ib_tests() {
  {
    Bench b(2048);
    AmdCoreRing ring(doorbell_config(RingType::kGfx), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
    CHECK(ring.init() == RingError::kNone);
    b.cp.attach_ring(FakeAmdCoreCp::Engine::kPm4, kRingGpu, 2048, ring.slot_address(ring.rptr_slot()));
    CHECK(ring_test_pm4(ring, b.mmio, CpGeneration::kGfx11, kScratchReg, false) == RingTestResult::kPassed);
    CHECK(b.bar.writes_to(uint64_t{kScratchReg} * 4).front() == kRingTestPreset);
    AmdCoreFences fences(b.wb, ring.fence_slot(), 2, b.time);
    CHECK(ib_test_pm4(ring, fences, CpGeneration::kGfx11, ArrayView<uint32_t>(b.ib_memory.data(), 64), kIbGpu, 1000) == RingTestResult::kPassed);
    CHECK(b.cp.seen.back() == "RELEASE_MEM" && b.wb.used() == 5);   // the test slot was given back
    // The fence never comes: time-out after the given ms, ring not ready.
    b.cp.ignore_fences = true;
    const uint64_t before = b.time.now_us();
    CHECK(ib_test_pm4(ring, fences, CpGeneration::kGfx11, ArrayView<uint32_t>(b.ib_memory.data(), 64), kIbGpu, 1000) ==
          RingTestResult::kFenceTimeout);
    CHECK(b.time.now_us() - before >= 1'000'000 && !ring.ready());
    // A hung engine: the ring test polls 100000 times, 1 us apart.
    ring.set_ready(true);
    b.cp.hung = true;
    const uint64_t t0 = b.time.now_us();
    CHECK(ring_test_pm4(ring, b.mmio, CpGeneration::kGfx11, kScratchReg, false) == RingTestResult::kTimeout);
    CHECK(b.time.now_us() - t0 >= kRingTestReads && !ring.ready());
    // A scratch register outside the UCONFIG range cannot be set with SET_UCONFIG_REG.
    CHECK(ring_test_pm4(ring, b.mmio, CpGeneration::kGfx11, 0x2040, false) == RingTestResult::kBadPacket);
  }
  {
    // KIQ: a WRITE_DATA register write instead.
    Bench b(1024);
    AmdCoreRing ring(doorbell_config(RingType::kKiq), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
    CHECK(ring.init() == RingError::kNone);
    b.cp.attach_ring(FakeAmdCoreCp::Engine::kPm4, kRingGpu, 1024, ring.slot_address(ring.rptr_slot()));
    CHECK(ring_test_pm4(ring, b.mmio, CpGeneration::kGfx10, 0x2040, true) == RingTestResult::kPassed);
    CHECK(b.cp.seen.back() == "WRITE_DATA");
  }
  {
    Bench b(256);
    AmdCoreRing ring(doorbell_config(RingType::kSdma), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
    CHECK(ring.init() == RingError::kNone);
    b.cp.attach_ring(FakeAmdCoreCp::Engine::kSdma, kRingGpu, 256, ring.slot_address(ring.rptr_slot()));
    CHECK(ring_test_sdma(ring, b.mmio, SdmaVersion::k6) == RingTestResult::kPassed);
    AmdCoreFences fences(b.wb, ring.fence_slot(), 2, b.time);
    CHECK(ib_test_sdma(ring, fences, SdmaVersion::k6, ArrayView<uint32_t>(b.ib_memory.data(), 64), kIbGpu, 1000) == RingTestResult::kPassed);
    CHECK(b.cp.error.empty() && b.cp.seen.size() >= 3 && b.cp.seen[b.cp.seen.size() - 2] == "SDMA_TRAP" && b.cp.seen.back() == "SDMA_NOP");
    if (!b.cp.error.empty()) printf("  cp: %s\n", b.cp.error.c_str());
    CHECK(b.ib_memory[5] == 0 && b.ib_memory[6] == 0 && b.ib_memory[7] == 0);   // three one-word NOPs after the WRITE
    // The IB lands somewhere else: the fence comes but the slot keeps its preset.
    b.cp.map(kIbGpu, b.scratch.data(), b.scratch.size());   // (later regions do not shadow earlier ones: still the IB)
    b.ib_memory.assign(64, 0);
    CHECK(ib_test_sdma(ring, fences, SdmaVersion::k6, ArrayView<uint32_t>(b.ib_memory.data(), 64), kIbGpu + 0x20, 1000) ==
          RingTestResult::kWrongValue);
    CHECK(ib_test_sdma(ring, fences, SdmaVersion::k6, ArrayView<uint32_t>(b.ib_memory.data(), 64), kIbGpu + 4, 1000) ==
          RingTestResult::kBadPacket);   // not 32-byte aligned
    b.cp.hung = true;
    CHECK(ring_test_sdma(ring, b.mmio, SdmaVersion::k6) == RingTestResult::kTimeout);
  }
}

void test_kiq() {
  Bench b(1024);
  AmdCoreRing ring(doorbell_config(RingType::kKiq), b.ring_view(), kRingGpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring.init() == RingError::kNone);
  b.cp.attach_ring(FakeAmdCoreCp::Engine::kPm4, kRingGpu, 1024, ring.slot_address(ring.rptr_slot()));
  AmdCoreFences fences(b.wb, ring.fence_slot(), ring_defaults(RingType::kKiq).hw_submissions, b.time);
  AmdCoreKiq kiq(ring, fences, CpGeneration::kGfx10, b.time);
  b.bar.poke(0x3000 * 4, 0x5A5A);
  uint32_t value = 0;
  CHECK(kiq.read_register(0x3000, &value) == KiqStatus::kOk && value == 0x5A5A);
  CHECK(b.wb.used() == 5);
  CHECK(kiq.write_register(0x3001, 0x77) == KiqStatus::kOk && b.bar.peek(0x3001 * 4) == 0x77);
  CHECK((b.cp.bodies[b.cp.bodies.size() - 2][0] >> 16 & 1) == 1);   // no address increment
  b.bar.poke(0x3003 * 4, 0x8);
  CHECK(kiq.write_then_wait(0x3002, 0x3003, 0x8, 0x8) == KiqStatus::kOk && b.bar.peek(0x3002 * 4) == 8 && b.cp.waits_failed.empty());
  CHECK(kiq.invalidate_tlbs(0x42, 0, true) == KiqStatus::kOk);
  CHECK(kiq.set_resources(~0ull, 0) == KiqStatus::kOk);
  MapQueue q;
  q.me = 1;
  q.doorbell_slot = 0x30;
  q.mqd_address = 0x10000;
  CHECK(kiq.map_queue(q) == KiqStatus::kOk);
  UnmapQueue u;
  u.doorbell_slot = 0x30;
  CHECK(kiq.unmap_queue(u) == KiqStatus::kOk);
  CHECK(kiq.query_status(0x30, KiqEngine::kCompute, kScratchGpu + 16, 0x99) == KiqStatus::kOk && b.scratch[4] == 0x99);
  CHECK(kiq.invalidate_tlbs(0x10000, 0, true) == KiqStatus::kBadRequest);
  const std::vector<std::string> order = {"COPY_DATA", "WRITE_DATA", "WRITE_DATA", "WRITE_DATA", "WAIT_REG_MEM", "WRITE_DATA",
                                          "INVALIDATE_TLBS", "WRITE_DATA", "SET_RESOURCES", "WRITE_DATA", "MAP_QUEUES", "WRITE_DATA",
                                          "UNMAP_QUEUES", "WRITE_DATA", "QUERY_STATUS", "WRITE_DATA"};
  CHECK(b.cp.seen == order);

  // The KIQ stops: without sleeping the request fails after the 5 ms poll; with sleeping after 1000 more 5 ms sleeps. The slot of a read
  // that timed out is not handed out again.
  b.cp.hung = true;
  uint64_t t0 = b.time.now_us();
  CHECK(kiq.write_register(0x3001, 1, false) == KiqStatus::kTimeout);
  CHECK(b.time.now_us() - t0 >= AmdCoreKiq::kPollUs && b.time.now_us() - t0 < AmdCoreKiq::kPollUs + 100);
  t0 = b.time.now_us();
  CHECK(kiq.read_register(0x3000, &value, true) == KiqStatus::kTimeout);
  CHECK(b.time.now_us() - t0 >= AmdCoreKiq::kPollUs + uint64_t{AmdCoreKiq::kRetries} * AmdCoreKiq::kSleepUs && b.wb.used() == 6);
  // The engine comes back late: a sleeping wait sees it.
  b.time.at(20'000, [&]() {
    b.cp.hung = false;
    b.cp.doorbell(ring.write_pointer());
  });
  CHECK(kiq.write_register(0x3004, 5, true) == KiqStatus::kOk && b.bar.peek(0x3004 * 4) == 5);
  // A ring marked not ready refuses everything.
  ring.set_ready(false);
  CHECK(kiq.write_register(0x3001, 1) == KiqStatus::kNotReady);
}

}  // namespace

int main() {
  test_writeback();
  test_defaults();
  test_ring_pm4();
  test_ring_slots_released();
  test_ring_sdma_and_registers();
  test_fences();
  test_hdp();
  test_vm_flush_and_job();
  test_ring_and_ib_tests();
  test_kiq();
  if (g_failed) {
    printf("AmdCoreRingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreRingTest: all passed\n");
  return 0;
}
