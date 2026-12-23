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

// Host test of the graphics-core fini of docs/Hardware/AMD/Vega.md 7.12, against FakeAmdGfx9Gpu with per-queue HQD_ACTIVE banks and the
// KIQ model of FakeAmdGfx9Kiq: suspend (fault interrupts off, one UNMAP_QUEUES RESET_QUEUES per kernel queue, CP halted, RLC stopped, no
// KIQ fini), unload (KIQ fini), an APU mode-2 reset (every active HQD dequeued, one that stays active forced off), a RAS-frozen fabric
// (no KIQ packets), a hung KIQ (reported, the CP still halted), a VF (graphics pipe halted, WPTR polling off, nothing else), Aldebaran
// and an XGMI-attached reset (the RLC left running), and Arcturus (no graphics pipe).
#include <stdio.h>
#include <map>
#include <mutex>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Kiq.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9GfxFini.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9Kiq;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

W w(hardware::amd_gfx9::reg::Reg r, uint64_t v) { return {gc_byte(r), v}; }

// HQD_ACTIVE per (me, pipe, queue), chosen by GRBM_GFX_CNTL; a dequeue request clears the selected queue unless it is stuck.
struct HqdBanks {
  explicit HqdBanks(FakeAmdGfx9Gpu& gpu) : gpu_(gpu) {
    gpu.bar.define(gc_byte(gcr::kCpHqdActive))
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          return active_[selected()];
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          active_[selected()] = static_cast<uint32_t>(v & 1);
        });
    gpu.bar.define(gc_byte(gcr::kCpHqdDequeueRequest)).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      if ((v & 1) && !stuck_[selected()]) active_[selected()] = 0;
      if (v & 1) ++requests;
    });
  }
  uint32_t selected() const {
    const uint32_t cntl = static_cast<uint32_t>(gpu_.bar.peek(gc_byte(gcr::kGrbmGfxCntl)));
    return gcr::kGrbmGfxCntl_Meid.take(cntl) * 64 + gcr::kGrbmGfxCntl_Pipeid.take(cntl) * 8 + gcr::kGrbmGfxCntl_Queueid.take(cntl);
  }
  void set(uint32_t me, uint32_t pipe, uint32_t queue, bool active, bool stuck = false) {
    std::lock_guard<std::mutex> guard(mutex_);
    active_[me * 64 + pipe * 8 + queue] = active;
    stuck_[me * 64 + pipe * 8 + queue] = stuck;
  }
  uint32_t active(uint32_t me, uint32_t pipe, uint32_t queue) {
    std::lock_guard<std::mutex> guard(mutex_);
    return active_[me * 64 + pipe * 8 + queue];
  }
  uint32_t requests = 0;

 private:
  FakeAmdGfx9Gpu& gpu_;
  std::mutex mutex_;
  std::map<uint32_t, uint32_t> active_;
  std::map<uint32_t, bool> stuck_;
};

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)), cp(gc), fini(gc, cp), hqds(gpu) {
    gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);
  }
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9Cp cp;
  AmdGfx9GfxFini fini;
  HqdBanks hqds;
};

// The KIQ ring and AmdgpuCore's KIQ on the model (as AmdGfx9CpTest builds them).
struct KiqRig {
  static constexpr uint64_t kWritebackGpu = 0x100000;
  static constexpr uint64_t kRingGpu = 0x200000;
  explicit KiqRig(Rig& rig)
      : kiq_doorbell(doorbell_dword(doorbell_indices(Chip::kVega10).kiq)),
        model(rig.gpu.bar, kiq_doorbell),
        writeback_words(core::AmdCoreWriteback::kWords, 0),
        ring_words(1024, 0),
        writeback(ArrayView<uint32_t>(writeback_words.data(), writeback_words.size()), kWritebackGpu),
        ring(config(kiq_doorbell), ArrayView<uint32_t>(ring_words.data(), ring_words.size()), kRingGpu, writeback, rig.mmio,
             &model.doorbells) {
    ok = ring.init() == core::RingError::kNone;
    model.attach(ring_words.data(), static_cast<uint32_t>(ring_words.size()), writeback_words.data(),
                 static_cast<uint32_t>(writeback_words.size()), kWritebackGpu, ring.rptr_slot());
    fences.emplace(writeback, ring.fence_slot(), core::ring_defaults(core::RingType::kKiq).hw_submissions, rig.time);
    kiq.emplace(ring, *fences, core::CpGeneration::kGfx9, rig.time);
  }
  static core::RingConfig config(uint32_t doorbell) {
    core::RingConfig c;
    c.type = core::RingType::kKiq;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = doorbell;
    c.doorbell_64 = true;
    return c;
  }
  uint32_t kiq_doorbell;
  FakeAmdGfx9Kiq model;
  std::vector<uint32_t> writeback_words, ring_words;
  core::AmdCoreWriteback writeback;
  core::AmdCoreRing ring;
  Optional<core::AmdCoreFences> fences;
  Optional<core::AmdCoreKiq> kiq;
  bool ok = false;
};

GcConfig config() {
  GcConfig c;
  c.shader_engines = 1;
  c.sh_per_se = 1;
  c.cu_per_sh = 4;
  c.rb_per_se = 1;
  return c;
}

std::vector<KernelQueue> queues() {
  std::vector<KernelQueue> q(2);
  for (uint32_t i = 0; i < 2; ++i) {
    q[i].place = kernel_compute_queue(i);
    q[i].doorbell_dword = doorbell_dword(doorbell_indices(Chip::kVega10).mec_ring0 + i);
    q[i].mqd_address = 0x300000 + 0x1000 * i;
  }
  return q;
}

void test_suspend() {
  Rig rig;
  KiqRig k(rig);
  CHECK(k.ok);
  const std::vector<KernelQueue> q = queues();
  GfxFiniParams p;
  p.config = config();
  p.queues = ArrayView<const KernelQueue>(q.data(), q.size());
  p.kiq = &*k.kiq;
  rig.gpu.bar.poke(gc_byte(gcr::kCpIntCntlRing0), 0xFFFFFFFFu);
  const GfxFiniResult result = rig.fini.fini(p);
  CHECK(result.status == GcStatus::kOk);
  CHECK(result.unmap == core::KiqStatus::kOk);
  CHECK_EQ(result.unmapped, 2);
  CHECK(result.rlc_stopped && !result.serdes_timeout && !result.kiq_timeout);
  // Two UNMAP_QUEUES, action RESET_QUEUES, each with its queue's doorbell.
  const auto packets = k.model.packets();
  CHECK_EQ(packets.size(), 2);
  for (size_t i = 0; i < packets.size() && i < 2; ++i) {
    CHECK_EQ((packets[i][0] >> 8) & 0xFF, FakeAmdGfx9Kiq::kUnmapQueues);
    CHECK_EQ(packets[i][1] & 3, 1);                                    // ACTION 1 = RESET_QUEUES
    CHECK_EQ((packets[i][2] >> 2) & 0x3FFFFFF, q[i].doorbell_dword);   // DOORBELL_OFFSET0
  }
  // Fault interrupts off, CP halted (graphics and MEC), RLC stopped; no KIQ fini on suspend.
  const uint32_t faults = gcr::kCpIntCntlRing0_PrivRegIntEnable.mask() | gcr::kCpIntCntlRing0_PrivInstrIntEnable.mask() |
                          gcr::kCpIntCntlRing0_OpcodeErrorIntEnable.mask();
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)) & faults, 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMeCntl)) & 0x15000000u, 0x15000000u);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMecCntl)) & 0x50000000u, 0x50000000u);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCntl)) & 1, 0);
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kCpHqdPqDoorbellControl)).empty());
  CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kCpMecCntl, rig.gpu.bar.peek(gc_byte(gcr::kCpMecCntl))), w(gcr::kRlcCntl, 0)}));
}

void test_unload_and_ras() {
  Rig rig;
  KiqRig k(rig);
  const std::vector<KernelQueue> q = queues();
  GfxFiniParams p;
  p.config = config();
  p.queues = ArrayView<const KernelQueue>(q.data(), q.size());
  p.kiq = &*k.kiq;
  p.reason = GfxFiniReason::kUnload;
  p.ras_fatal = true;
  const GfxFiniResult result = rig.fini.fini(p);
  CHECK(result.status == GcStatus::kOk);
  CHECK_EQ(result.unmapped, 0);
  CHECK(k.model.packets().empty());   // the fabric is frozen: no KIQ traffic
  // KIQ fini ran (the KIQ selected, its doorbell control cleared), before the MEC halt.
  CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kGrbmGfxCntl, grbm_gfx_cntl_value(2, 1, 0, 0)), w(gcr::kCpHqdPqDoorbellControl, 0x40000000),
                                    w(gcr::kCpHqdPqDoorbellControl, 0), w(gcr::kCpMecCntl, rig.gpu.bar.peek(gc_byte(gcr::kCpMecCntl)))}));
  // Without a KIQ step 2 is skipped as well.
  Rig none;
  GfxFiniParams n;
  n.config = config();
  n.queues = p.queues;
  CHECK(none.fini.fini(n).unmapped == 0);
}

void test_hung_kiq() {
  Rig rig;
  KiqRig k(rig);
  k.model.set_hung(true);
  const std::vector<KernelQueue> q = queues();
  GfxFiniParams p;
  p.config = config();
  p.queues = ArrayView<const KernelQueue>(q.data(), q.size());
  p.kiq = &*k.kiq;
  const GfxFiniResult result = rig.fini.fini(p);
  CHECK(result.unmap != core::KiqStatus::kOk);
  CHECK_EQ(result.unmapped, 0);
  // The CP is halted anyway.
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMecCntl)) & 0x50000000u, 0x50000000u);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCntl)) & 1, 0);
}

void test_apu_mode2() {
  Rig rig(Chip::kRaven);
  rig.hqds.set(1, 0, 0, true);
  rig.hqds.set(1, 3, 7, true);
  rig.hqds.set(2, 0, 2, true, /*stuck=*/true);
  rig.hqds.set(2, 1, 0, true);   // the KIQ
  GfxFiniParams p;
  p.config = config();
  p.reason = GfxFiniReason::kApuMode2Reset;
  const GfxFiniResult result = rig.fini.fini(p);
  CHECK_EQ(result.hqds_stuck, 1);
  CHECK_EQ(rig.hqds.active(1, 0, 0), 0);
  CHECK_EQ(rig.hqds.active(1, 3, 7), 0);
  CHECK_EQ(rig.hqds.active(2, 0, 2), 0);   // forced off
  CHECK_EQ(rig.hqds.active(2, 1, 0), 0);
  CHECK_EQ(rig.hqds.requests, 4);          // only the active queues were asked
  CHECK(!result.kiq_timeout);              // the KIQ was already off when its fini ran
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kCpHqdPqDoorbellControl)).size() == 2);   // KIQ fini ran
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxCntl)), 0);
  CHECK(result.rlc_stopped);
  // A dGPU "mode 2" request is not an APU mode-2 reset: no HQD walk, no KIQ fini.
  Rig dgpu;
  dgpu.hqds.set(1, 0, 0, true);
  CHECK(dgpu.fini.fini(p).hqds_stuck == 0);
  CHECK_EQ(dgpu.hqds.active(1, 0, 0), 1);
  CHECK(dgpu.gpu.bar.writes_to(gc_byte(gcr::kCpHqdPqDoorbellControl)).empty());
  // deactivate_all_hqds alone with nothing active writes only the selections.
  Rig idle(Chip::kRaven);
  idle.gpu.bar.clear_log();
  CHECK_EQ(idle.fini.deactivate_all_hqds(), 0);
  CHECK(idle.gpu.bar.writes_to(gc_byte(gcr::kCpHqdDequeueRequest)).empty());
  CHECK_EQ(idle.gpu.bar.writes_to(gc_byte(gcr::kGrbmGfxCntl)).size(), 1 + 2 * 4 * 8 + 1);   // the first selection, every queue, then 0
}

void test_rlc_kept() {
  // Aldebaran: the RLC controls the graphics clock and is never stopped; no graphics pipe to halt.
  Rig alde(Chip::kAldebaran);
  GfxFiniParams p;
  p.config = config();
  alde.gpu.bar.clear_log();
  GfxFiniResult result = alde.fini.fini(p);
  CHECK(!result.rlc_stopped);
  CHECK_EQ(alde.gpu.bar.peek(gc_byte(gcr::kRlcCntl)) & 1, 1);
  CHECK(alde.gpu.bar.writes_to(gc_byte(gcr::kCpMeCntl)).empty());
  CHECK(!alde.gpu.bar.writes_to(gc_byte(gcr::kCpMecCntl)).empty());
  // An XGMI-attached GPU in a reset keeps the RLC; on suspend it is stopped.
  Rig vega20(Chip::kVega20);
  p.xgmi_cpu_attached = true;
  p.reason = GfxFiniReason::kReset;
  CHECK(!vega20.fini.fini(p).rlc_stopped);
  Rig vega20b(Chip::kVega20);
  p.reason = GfxFiniReason::kSuspend;
  CHECK(vega20b.fini.fini(p).rlc_stopped);
  // Arcturus: no graphics pipe.
  Rig arct(Chip::kArcturus);
  arct.gpu.bar.clear_log();
  CHECK(arct.fini.fini(p).rlc_stopped);
  CHECK(arct.gpu.bar.writes_to(gc_byte(gcr::kCpMeCntl)).empty());
}

void test_virtual_function() {
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio(gpu.bar, time);
  const Bases b = bases(Chip::kVega10);
  core::RlcgRegisters regs;
  CHECK(core::rlcg_registers(core::IpVersion{9, 0, 1, 0, 0}, ArrayView<const uint32_t>(b.gc, 2), &regs));
  const uint64_t scratch1 = 4ull * regs.scratch1;
  uint32_t rlc_writes = 0;
  gpu.bar.define(4ull * regs.spare_int).on_write([&](uint64_t) {
    ++rlc_writes;
    gpu.bar.poke(scratch1, gpu.bar.peek(scratch1) & ~0xFFFFFull);
  });
  core::AmdCoreRlcg rlcg(mmio, regs);
  AmdGfx9Gc gc(mmio, Chip::kVega10, b, &rlcg);
  AmdGfx9Cp cp(gc);
  AmdGfx9GfxFini fini(gc, cp);
  gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);
  gpu.bar.poke(gc_byte(gcr::kCpPqWptrPollCntl), 0x80000020u);
  GfxFiniParams p;
  p.config = config();
  p.reason = GfxFiniReason::kUnload;
  CHECK(fini.fini(p).status == GcStatus::kOk);
  CHECK(rlc_writes >= 1);                                          // CP_ME_CNTL through the RLC path
  CHECK_EQ(gpu.bar.peek(gc_byte(gcr::kCpPqWptrPollCntl)), 0x20);   // EN cleared, PERIOD kept
  CHECK_EQ(gpu.bar.peek(gc_byte(gcr::kRlcCntl)) & 1, 1);           // the RLC is the host's
  CHECK(gpu.bar.writes_to(gc_byte(gcr::kCpMecCntl)).empty());       // stops after step 3
  CHECK(gpu.bar.writes_to(gc_byte(gcr::kCpHqdPqDoorbellControl)).empty());
}

}  // namespace

int main() {
  test_suspend();
  test_unload_and_ras();
  test_hung_kiq();
  test_apu_mode2();
  test_rlc_kept();
  test_virtual_function();
  if (g_failed) {
    printf("AmdGfx9GfxFiniTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9GfxFiniTest: all passed\n");
  return 0;
}
