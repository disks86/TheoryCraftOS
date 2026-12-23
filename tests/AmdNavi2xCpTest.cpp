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

// Test of the GC 10.3 command processor (docs/Hardware/AMD/Navi2x.md 7.7, 10.1, 10.2, 4.1, 6; Navi1x.md 7.9, 9.5, 10.2 to 10.7): the queue
// layout helpers, the compute and graphics MQDs word by word against values worked out by hand from Navi1x.md 10.2 and the word numbers
// of Navi2x.Packets.md 3.1 / 3.3 (written here as numbers, not taken from the generated header), every refusal of the builders, the KIQ
// register commit in the order of Navi1x.md 10.3 (with the dequeue of an active queue, the VF variant, a time-out and a dead device), the
// legacy CP_RB0 / CP_RB1 programming, the whole bring-up against a model command processor (tests/FakeAmdNavi2xCp.hpp) in the MQD and the
// legacy modes, the configuration refusals, a ring whose test fails, a KIQ that does not answer, the IB test with its two failure
// kinds, graphics preemption, the stop with the Van Gogh order, and the ring packets of register access (HDP flush, VM flush on the
// GFXHUB and on MMHUB 2.3, the KIQ flush), and the register access of a virtual function (direct, RLCG with RLC_SPARE_INT_0 on Navi 21
// and RLC_SPARE_INT on the others, the KIQ in runtime mode, and the RLC's failure statuses), and graphics power gating (15.4: the APU RLC sequence in safe mode around the GFXOFF vote,
// the discrete vote alone, its failures, several threads gating at once, and its use as the Van Gogh shutdown hook).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <deque>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdNavi2xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVfAccess.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;
using navi2xtest::FakeAmdNavi2xCp;
namespace ac = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// MMIO byte offsets of Navi2x.KernelRegisters.md (default GC bases).
constexpr uint64_t kGrbmGfxCntl = 0x08088;
constexpr uint64_t kRlcCpSchedulers = 0x3B284;
constexpr uint64_t kCpMeCntl = 0x086D8, kCpMecCntl = 0x086D4, kCpStat = 0x08680;
constexpr uint64_t kCpHqdActive = 0x0C82C, kCpHqdDequeueRequest = 0x0C884, kCpPqWptrPollCntl = 0x0C20C, kCpHqdPqDoorbellControl = 0x0C860;
constexpr uint64_t kCpHqdEopBaseAddr = 0x0C8B8, kCpHqdEopBaseAddrHi = 0x0C8BC, kCpHqdEopControl = 0x0C8C0;
constexpr uint64_t kCpMqdBaseAddr = 0x0C824, kCpMqdBaseAddrHi = 0x0C828, kCpMqdControl = 0x0C8AC;
constexpr uint64_t kCpHqdPqBase = 0x0C844, kCpHqdPqBaseHi = 0x0C848, kCpHqdPqControl = 0x0C868;
constexpr uint64_t kCpHqdPqRptrReportAddr = 0x0C850, kCpHqdPqRptrReportAddrHi = 0x0C854, kCpHqdPqWptrPollAddr = 0x0C858;
constexpr uint64_t kCpHqdPqWptrPollAddrHi = 0x0C85C, kCpMecDoorbellRangeLower = 0x0C170, kCpMecDoorbellRangeUpper = 0x0C174;
constexpr uint64_t kCpHqdPqWptrLo = 0x0C8FC, kCpHqdPqWptrHi = 0x0C900, kCpHqdVmid = 0x0C830, kCpHqdPersistentState = 0x0C834;
constexpr uint64_t kCpPqStatus = 0x0C2E0, kCpHqdPqRptr = 0x0C84C;
constexpr uint64_t kCpRbWptrDelay = 0x08704, kCpRbVmid = 0x0C144, kCpRb0Cntl = 0x0C104, kCpRb0Wptr = 0x0C150, kCpRb0WptrHi = 0x0C154;
constexpr uint64_t kCpRb0RptrAddr = 0x0C10C, kCpRb0RptrAddrHi = 0x0C110, kCpRbWptrPollAddrLo = 0x0C3AC, kCpRbWptrPollAddrHi = 0x0C3B0;
constexpr uint64_t kCpRb0Base = 0x0C100, kCpRb0BaseHi = 0x0C2C4, kCpRbDoorbellControl = 0x0C3B4, kCpRbDoorbellRangeLower = 0x0C168;
constexpr uint64_t kCpRbDoorbellRangeUpper = 0x0C16C, kCpRbActive = 0x0C680;
constexpr uint64_t kCpRb1Cntl = 0x0C184, kCpRb1Wptr = 0x0C158, kCpRb1WptrHi = 0x0C15C, kCpRb1RptrAddr = 0x0C188, kCpRb1RptrAddrHi = 0x0C18C;
constexpr uint64_t kCpRb1Base = 0x0C180, kCpRb1BaseHi = 0x0C2C8, kCpRb1Active = 0x0C684;
constexpr uint64_t kScratchReg0 = 0x30100, kCpMaxContext = 0x0C2B8, kCpDeviceId = 0x0C12C;

// Navi2x.Packets.md 3.3 / 3.1 word numbers.
constexpr uint32_t kCmHeader = 0, kCmPipelinestat = 11, kCmSe0 = 23, kCmSe1 = 24, kCmSe2 = 26, kCmSe3 = 27, kCmMisc = 32;
constexpr uint32_t kCmMqdBaseLo = 128, kCmMqdBaseHi = 129, kCmActive = 130, kCmVmid = 131, kCmPersistent = 132, kCmPipePrio = 133;
constexpr uint32_t kCmQueuePrio = 134, kCmQuantum = 135, kCmPqBaseLo = 136, kCmPqBaseHi = 137, kCmRptrLo = 139, kCmRptrHi = 140;
constexpr uint32_t kCmWptrLo = 141, kCmWptrHi = 142, kCmDoorbell = 143, kCmPqControl = 145, kCmIbControl = 149, kCmMqdControl = 162;
constexpr uint32_t kCmEopLo = 165, kCmEopHi = 166, kCmEopControl = 167;
constexpr uint32_t kGmMqdBase = 128, kGmMqdBaseHi = 129, kGmActive = 130, kGmVmid = 131, kGmPrio = 134, kGmQuantum = 135, kGmBase = 136;
constexpr uint32_t kGmBaseHi = 137, kGmRptr = 138, kGmRptrAddr = 139, kGmRptrAddrHi = 140, kGmWptrLo = 141, kGmWptrHi = 142;
constexpr uint32_t kGmDoorbell = 143, kGmCntl = 145, kGmControl = 162;

uint64_t index_of_write(const RegisterModel& m, uint64_t offset, uint64_t value, uint64_t from = 0) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return i;
  return ~uint64_t{0};
}
uint64_t index_of_offset(const RegisterModel& m, uint64_t offset, uint64_t from = 0) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return ~uint64_t{0};
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Layout
// ------------------------------------------------------------------------------------------------------------------------------------

void test_layout() {
  // 4.1: 64-bit doorbell numbers, slot = number x 2.
  CHECK_EQ(cp_doorbell_slot(kKiqDoorbell), 0);
  CHECK_EQ(cp_doorbell_slot(kGfxDoorbells[0]), 0x116);
  CHECK_EQ(cp_doorbell_slot(kGfxDoorbells[1]), 0x118);
  CHECK_EQ(cp_doorbell_slot(kComputeDoorbellFirst + 7), 0x14);
  // Spread over the four pipes first.
  const QueueLocation r5 = compute_ring_location(5);
  CHECK_EQ(r5.me, 1);
  CHECK_EQ(r5.pipe, 1);
  CHECK_EQ(r5.queue, 1);
  // The KIQ takes the first free queue of pipe 3.
  CHECK_EQ(kiq_location(0).queue, 0);
  CHECK_EQ(kiq_location(3).queue, 0);
  CHECK_EQ(kiq_location(4).queue, 1);
  CHECK_EQ(kiq_location(7).queue, 1);
  CHECK_EQ(kiq_location(8).queue, 2);
  CHECK_EQ(kiq_location(8).pipe, 3);
  for (uint32_t n = 0; n <= kMaxComputeRings; ++n) {
    const QueueLocation k = kiq_location(n);
    for (uint32_t i = 0; i < n; ++i) {
      const QueueLocation c = compute_ring_location(i);
      CHECK(!(c.pipe == k.pipe && c.queue == k.queue));
    }
  }
  // Queue mask: 4 queues per pipe on GC 10.3.
  CHECK_EQ(compute_queue_mask_bit(QueueLocation{1, 0, 0}), 0);
  CHECK_EQ(compute_queue_mask_bit(QueueLocation{1, 2, 1}), 9);
  CHECK_EQ(compute_queue_mask_bit(QueueLocation{2, 0, 0}), 16);
  // HDP flush bits of Navi1x.md 10.4.
  CHECK_EQ(hdp_flush_bit(CpRingKind::kGfx, QueueLocation{0, 1, 0}), 0x2);
  CHECK_EQ(hdp_flush_bit(CpRingKind::kCompute, QueueLocation{1, 2, 0}), 0x10);
  CHECK_EQ(hdp_flush_bit(CpRingKind::kCompute, QueueLocation{2, 1, 0}), 0x80);
  CHECK_EQ(hdp_flush_bit(CpRingKind::kKiq, QueueLocation{1, 3, 0}), 0x200);
  CHECK(strcmp(cp_status_name(CpStatus::kRingTestFailed), "ring test failed") == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------
// MQDs
// ------------------------------------------------------------------------------------------------------------------------------------

ComputeMqdInput compute_input() {
  ComputeMqdInput in;
  in.mqd_gpu = 0x0000008123456000ull;
  in.ring_gpu = 0x0000008100010000ull;
  in.ring_words = 1024;
  in.eop_gpu = 0x0000008100020100ull;
  in.rptr_gpu = 0x0000008100030040ull;
  in.wptr_gpu = 0x0000008100030060ull;
  in.use_doorbell = true;
  in.doorbell_slot = 0x6;
  return in;
}

void test_compute_mqd() {
  std::vector<uint32_t> m(512, 0x5A5A5A5Au);
  ArrayView<uint32_t> v(m.data(), m.size());
  ComputeQueueDefaults d;
  d.persistent_state = 1u << 20;   // WPP_CLAMP_EN stays as the register had it
  d.pq_control = 1u << 14;         // QUEUE_FULL_EN stays
  CHECK(build_compute_mqd(compute_input(), d, v));
  CHECK_EQ(m[kCmHeader], 0xC0310800u);
  CHECK_EQ(m[kCmPipelinestat], 1);
  CHECK_EQ(m[kCmSe0], 0xFFFFFFFFu);
  CHECK_EQ(m[kCmSe1], 0xFFFFFFFFu);
  CHECK_EQ(m[kCmSe2], 0xFFFFFFFFu);
  CHECK_EQ(m[kCmSe3], 0xFFFFFFFFu);
  CHECK_EQ(m[kCmMisc], 3);
  CHECK_EQ(m[kCmEopLo], 0x81000201u);   // 0x8100020100 >> 8
  CHECK_EQ(m[kCmEopHi], 0);
  CHECK_EQ(m[kCmEopControl], 8);        // log2(2048 / 4) - 1
  CHECK_EQ(m[kCmDoorbell], (0x6u << 2) | (1u << 30));
  CHECK_EQ(m[kCmMqdBaseLo], 0x23456000u);
  CHECK_EQ(m[kCmMqdBaseHi], 0x81u);
  CHECK_EQ(m[kCmMqdControl], 0);
  CHECK_EQ(m[kCmPqBaseLo], 0x81000100u);
  CHECK_EQ(m[kCmPqBaseHi], 0);
  // QUEUE_SIZE 9 (log2(4096 / 4) - 1), RPTR_BLOCK_SIZE 9 << 8, UNORD 28, PRIV 30, KMD 31, and the kept QUEUE_FULL_EN.
  CHECK_EQ(m[kCmPqControl], 0x9u | 0x900u | (1u << 14) | (1u << 28) | (1u << 30) | (1u << 31));
  CHECK_EQ(m[kCmRptrLo], 0x00030040u);
  CHECK_EQ(m[kCmRptrHi], 0x81u);
  CHECK_EQ(m[kCmWptrLo], 0x00030060u);
  CHECK_EQ(m[kCmWptrHi], 0x81u);
  CHECK_EQ(m[kCmVmid], 0);
  CHECK_EQ(m[kCmPersistent], (0x53u << 8) | (1u << 20));
  CHECK_EQ(m[kCmIbControl], 3u << 20);
  CHECK_EQ(m[kCmQuantum], 0x111u);      // EN, SCALE 1 at bit 4, DURATION 1 at bit 8
  CHECK_EQ(m[kCmPipePrio], 0);
  CHECK_EQ(m[kCmQueuePrio], 0);
  CHECK_EQ(m[kCmActive], 0);
  // Every other word is zero.
  uint32_t nonzero = 0;
  for (uint32_t w : m) nonzero += w != 0;
  CHECK_EQ(nonzero, 21);

  // High priority and the KIQ's active bit; no doorbell.
  ComputeMqdInput in = compute_input();
  in.high_priority = true;
  in.active = true;
  in.use_doorbell = false;
  ComputeQueueDefaults dd;
  dd.pq_doorbell_control = 0xFFFFFFFFu;
  CHECK(build_compute_mqd(in, dd, v));
  CHECK_EQ(m[kCmPipePrio], 2);
  CHECK_EQ(m[kCmQueuePrio], 15);
  CHECK_EQ(m[kCmPqControl] & (1u << 29), 1u << 29);
  CHECK_EQ(m[kCmActive], 1);
  CHECK_EQ(m[kCmDoorbell], 0);

  // Refusals leave the view untouched.
  auto refused = [&](ComputeMqdInput bad, uint32_t words = 512) {
    std::vector<uint32_t> b(words, 0x77u);
    const bool ok = build_compute_mqd(bad, ComputeQueueDefaults{}, ArrayView<uint32_t>(b.data(), b.size()));
    bool untouched = true;
    for (uint32_t w : b) untouched = untouched && w == 0x77u;
    return !ok && untouched;
  };
  ComputeMqdInput bad = compute_input();
  bad.mqd_gpu += 0x800;
  CHECK(refused(bad));
  bad = compute_input();
  bad.ring_gpu += 0x40;
  CHECK(refused(bad));
  bad = compute_input();
  bad.ring_words = 1000;
  CHECK(refused(bad));
  bad.ring_words = 128;
  CHECK(refused(bad));
  bad.ring_words = 1u << 21;
  CHECK(refused(bad));
  bad = compute_input();
  bad.eop_gpu += 4;
  CHECK(refused(bad));
  bad = compute_input();
  bad.rptr_gpu += 2;
  CHECK(refused(bad));
  bad = compute_input();
  bad.wptr_gpu = uint64_t{1} << 48;
  CHECK(refused(bad));
  bad = compute_input();
  bad.doorbell_slot = 1u << 26;
  CHECK(refused(bad));
  CHECK(refused(compute_input(), 511));
}

void test_gfx_mqd() {
  std::vector<uint32_t> m(512, 0x5A5A5A5Au);
  ArrayView<uint32_t> v(m.data(), m.size());
  GfxMqdInput in;
  in.mqd_gpu = 0x0000008100040000ull;
  in.ring_gpu = 0x0000008200000000ull;
  in.ring_words = 2048;
  in.rptr_gpu = 0x0000008100030080ull;
  in.wptr_gpu = 0x00000081000300A0ull;
  in.use_doorbell = true;
  in.doorbell_slot = 0x116;
  GfxQueueDefaults d;
  d.mqd_control = 3u << 24;   // CACHE_POLICY is cleared
  d.quantum = 5u << 8;        // QUANTUM_DURATION stays
  CHECK(build_gfx_mqd(in, d, v));
  CHECK_EQ(m[kGmMqdBase], 0x00040000u);
  CHECK_EQ(m[kGmMqdBaseHi], 0x81u);
  CHECK_EQ(m[kGmControl], 1u << 8);   // PRIV_STATE
  CHECK_EQ(m[kGmVmid], 0);
  CHECK_EQ(m[kGmPrio], 0);
  CHECK_EQ(m[kGmQuantum], (5u << 8) | 1);
  CHECK_EQ(m[kGmBase], 0x82000000u);
  CHECK_EQ(m[kGmBaseHi], 0);
  CHECK_EQ(m[kGmRptrAddr], 0x00030080u);
  CHECK_EQ(m[kGmRptrAddrHi], 0x81u);
  CHECK_EQ(m[kGmWptrLo], 0x000300A0u);
  CHECK_EQ(m[kGmWptrHi], 0x81u);
  CHECK_EQ(m[kGmCntl], 10u | (8u << 8));   // RB_BUFSZ log2(8192 / 4) - 1 = 10, RB_BLKSZ 8
  CHECK_EQ(m[kGmDoorbell], (0x116u << 2) | (1u << 30));
  CHECK_EQ(m[kGmRptr], 0);
  CHECK_EQ(m[kGmActive], 1);
  uint32_t nonzero = 0;
  for (uint32_t w : m) nonzero += w != 0;
  CHECK_EQ(nonzero, 12);

  in.priority_level = 1;
  in.use_doorbell = false;
  d.doorbell_control = (1u << 30) | (7u << 2);
  CHECK(build_gfx_mqd(in, d, v));
  CHECK_EQ(m[kGmPrio], 1);
  CHECK_EQ(m[kGmDoorbell], 7u << 2);   // enable cleared
  in.priority_level = 16;
  CHECK(!build_gfx_mqd(in, d, v));
  in.priority_level = 0;
  in.ring_gpu += 0x10;
  CHECK(!build_gfx_mqd(in, d, v));
}

// ------------------------------------------------------------------------------------------------------------------------------------
// The rig: register BAR, doorbells, the model CP, write-back, rings, the KIQ.
// ------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kWritebackWord = 0, kKiqRingWord = 0x2000, kGfxRingWord = 0x3000, kComputeRingWord = 0x5000;
constexpr uint32_t kMqdWord = 0x8000, kEopWord = 0xC000, kIbWord = 0xE000, kSlotWord = 0xE100;

struct Rig {
  explicit Rig(Chip chip, uint32_t compute = 4, bool legacy = false, bool legacy_doorbell = true)
      : info(chip_info(chip)), bar("bar", 0x80000), doorbells("doorbells", 0x1000), mmio(bar, time), gfx(mmio, *info),
        cp_model(bar, doorbells),
        writeback(ArrayView<uint32_t>(cp_model.memory.data() + kWritebackWord, ac::AmdCoreWriteback::kWords), FakeAmdNavi2xCp::gpu_of(kWritebackWord)) {
    backups.resize(1 + kGfxRings + kMaxComputeRings, std::vector<uint32_t>(512, 0));
    ac::RingConfig k;
    k.type = ac::RingType::kKiq;
    k.wptr_64 = true;
    k.use_doorbell = true;
    k.doorbell_slot = cp_doorbell_slot(kKiqDoorbell);
    k.doorbell_64 = true;
    rings.emplace_back(k, words(kKiqRingWord, 1024), FakeAmdNavi2xCp::gpu_of(kKiqRingWord), writeback, mmio, &doorbells);
    for (uint32_t p = 0; p < kGfxRings; ++p) {
      ac::RingConfig g;
      g.type = ac::RingType::kGfx;
      g.wptr_64 = true;
      g.use_doorbell = !legacy || legacy_doorbell;
      g.doorbell_slot = cp_doorbell_slot(kGfxDoorbells[p]);
      g.doorbell_64 = true;
      if (!g.use_doorbell) {
        g.wptr_reg = static_cast<uint32_t>((p == 0 ? kCpRb0Wptr : kCpRb1Wptr) / 4);
        g.wptr_hi_reg = static_cast<uint32_t>((p == 0 ? kCpRb0WptrHi : kCpRb1WptrHi) / 4);
      }
      rings.emplace_back(g, words(kGfxRingWord + p * 0x800, 2048), FakeAmdNavi2xCp::gpu_of(kGfxRingWord + p * 0x800), writeback, mmio,
                         &doorbells);
    }
    for (uint32_t i = 0; i < kMaxComputeRings; ++i) {
      ac::RingConfig c;
      c.type = ac::RingType::kCompute;
      c.wptr_64 = true;
      c.use_doorbell = true;
      c.doorbell_slot = cp_doorbell_slot(kComputeDoorbellFirst + i);
      c.doorbell_64 = true;
      rings.emplace_back(c, words(kComputeRingWord + i * 0x400, 1024), FakeAmdNavi2xCp::gpu_of(kComputeRingWord + i * 0x400), writeback,
                         mmio, &doorbells);
    }
    for (ac::AmdCoreRing& r : rings) CHECK(r.init() == ac::RingError::kNone);
    kiq_fences = std::make_unique<ac::AmdCoreFences>(writeback, rings[0].fence_slot(), ac::ring_defaults(ac::RingType::kKiq).hw_submissions,
                                                     time);
    kiq = std::make_unique<ac::AmdCoreKiq>(rings[0], *kiq_fences, ac::CpGeneration::kGfx10, time);
    cp = std::make_unique<AmdNavi2xCp>(gfx, *kiq);

    config.kiq = queue(0, 0);
    for (uint32_t p = 0; p < kGfxRings; ++p) config.gfx[p] = queue(1 + p, 1 + p);
    for (uint32_t i = 0; i < kMaxComputeRings; ++i) config.compute[i] = queue(1 + kGfxRings + i, 1 + kGfxRings + i);
    config.compute_rings = compute;
    config.legacy_gfx = legacy;
    config.cleaner_shader_gpu = FakeAmdNavi2xCp::gpu_of(0xF000);
  }
  ArrayView<uint32_t> words(uint32_t at, uint32_t count) { return ArrayView<uint32_t>(cp_model.memory.data() + at, count); }
  CpQueue queue(uint32_t ring, uint32_t index) {
    CpQueue q;
    q.ring = &rings[ring];
    q.memory.mqd = words(kMqdWord + index * 0x400, 512);
    q.memory.mqd_gpu = FakeAmdNavi2xCp::gpu_of(kMqdWord + index * 0x400);
    q.memory.backup = ArrayView<uint32_t>(backups[index].data(), 512);
    q.memory.eop_gpu = FakeAmdNavi2xCp::gpu_of(kEopWord + index * 0x200);
    return q;
  }
  ac::AmdCoreRing& kiq_ring() { return rings[0]; }
  ac::AmdCoreRing& gfx_ring(uint32_t p) { return rings[1 + p]; }
  ac::AmdCoreRing& compute_ring(uint32_t i) { return rings[1 + kGfxRings + i]; }

  const ChipInfo* info;
  RegisterModel bar;
  RegisterModel doorbells;
  drivertest::FakeDriverTime time;
  ac::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
  FakeAmdNavi2xCp cp_model;
  ac::AmdCoreWriteback writeback;
  std::deque<ac::AmdCoreRing> rings;
  std::vector<std::vector<uint32_t>> backups;
  std::unique_ptr<ac::AmdCoreFences> kiq_fences;
  std::unique_ptr<ac::AmdCoreKiq> kiq;
  std::unique_ptr<AmdNavi2xCp> cp;
  CpConfig config;
};

// ------------------------------------------------------------------------------------------------------------------------------------
// KIQ commit and legacy rings
// ------------------------------------------------------------------------------------------------------------------------------------

void test_commit_kiq() {
  Rig rig(Chip::kNavi21);
  std::vector<uint32_t> m(512, 0);
  for (uint32_t i = 0; i < 512; ++i) m[i] = 0x1000 + i;
  m[kCmDoorbell] = (0u << 2) | (1u << 30);
  m[kCmActive] = 1;
  m[152] = 0;   // cp_hqd_dequeue_request
  m[138] = 0;   // cp_hqd_pq_rptr
  m[182] = 0;   // cp_hqd_pq_wptr_lo
  m[183] = 0;
  // The queue is active; a dequeue request deactivates it.
  rig.bar.poke(kCpHqdActive, 1);
  rig.bar.define(kCpHqdDequeueRequest).on_write([&](uint64_t v) {
    if (v == 1) rig.bar.poke(kCpHqdActive, 0);
  });
  rig.bar.poke(kCpPqWptrPollCntl, 0x80000010u);
  rig.bar.clear_log();
  const QueueLocation q{1, 3, 1};
  CHECK(rig.cp->commit_kiq(q, ArrayView<const uint32_t>(m.data(), m.size()), true, false) == CpStatus::kOk);
  const uint64_t sel = AmdNavi2xGfx::grbm_cntl_value(1, 3, 1, 0);
  const std::vector<RegisterModel::Write> w = rig.bar.writes();
  CHECK(!w.empty() && w.front().offset == kGrbmGfxCntl && w.front().value == sel);
  CHECK(w.back().offset == kGrbmGfxCntl && w.back().value == 0);
  // Step 1, 2 (dequeue then the pointers), 3, 4 in order, 5, 6.
  uint64_t at = index_of_write(rig.bar, kCpPqWptrPollCntl, 0x10);
  CHECK(at != ~uint64_t{0});
  at = index_of_write(rig.bar, kCpHqdDequeueRequest, 1, at);
  CHECK(at != ~uint64_t{0});
  const struct {
    uint64_t offset;
    uint32_t value;
  } order[] = {
      {kCpHqdDequeueRequest, 0}, {kCpHqdPqRptr, 0}, {kCpHqdPqWptrLo, 0}, {kCpHqdPqWptrHi, 0}, {kCpHqdPqDoorbellControl, 0},
      {kCpHqdEopBaseAddr, m[kCmEopLo]}, {kCpHqdEopBaseAddrHi, m[kCmEopHi]}, {kCpHqdEopControl, m[kCmEopControl]},
      {kCpMqdBaseAddr, m[kCmMqdBaseLo]}, {kCpMqdBaseAddrHi, m[kCmMqdBaseHi]}, {kCpMqdControl, m[kCmMqdControl]},
      {kCpHqdPqBase, m[kCmPqBaseLo]}, {kCpHqdPqBaseHi, m[kCmPqBaseHi]}, {kCpHqdPqControl, m[kCmPqControl]},
      {kCpHqdPqRptrReportAddr, m[kCmRptrLo]}, {kCpHqdPqRptrReportAddrHi, m[kCmRptrHi]}, {kCpHqdPqWptrPollAddr, m[kCmWptrLo]},
      {kCpHqdPqWptrPollAddrHi, m[kCmWptrHi]}, {kCpMecDoorbellRangeLower, 0}, {kCpMecDoorbellRangeUpper, 0x114u << 2},
      {kCpHqdPqDoorbellControl, m[kCmDoorbell]}, {kCpHqdPqWptrLo, 0}, {kCpHqdPqWptrHi, 0}, {kCpHqdVmid, m[kCmVmid]},
      {kCpHqdPersistentState, m[kCmPersistent]}, {kCpHqdActive, 1}, {kCpPqStatus, 2},
  };
  for (const auto& o : order) {
    const uint64_t next = index_of_write(rig.bar, o.offset, o.value, at + 1);
    if (next == ~uint64_t{0}) printf("  missing write 0x%llx = 0x%x\n", (unsigned long long)o.offset, o.value);
    CHECK(next != ~uint64_t{0});
    at = next;
  }

  // Inactive queue: no dequeue; a VF deactivates first.
  Rig vf(Chip::kNavi21);
  CHECK(vf.cp->commit_kiq(q, ArrayView<const uint32_t>(m.data(), m.size()), false, true) == CpStatus::kOk);
  CHECK(vf.bar.writes_to(kCpHqdDequeueRequest).empty());
  CHECK_EQ(index_of_offset(vf.bar, kCpHqdActive), index_of_write(vf.bar, kCpHqdActive, 0));
  CHECK(index_of_write(vf.bar, kCpHqdActive, 0) < index_of_offset(vf.bar, kCpPqWptrPollCntl));
  CHECK(vf.bar.writes_to(kCpMecDoorbellRangeLower).empty());
  CHECK(vf.bar.writes_to(kCpPqStatus).empty());

  // An active queue that never deactivates: time-out, and the selection is still given back.
  Rig stuck(Chip::kNavi21);
  stuck.bar.poke(kCpHqdActive, 1);
  CHECK(stuck.cp->commit_kiq(q, ArrayView<const uint32_t>(m.data(), m.size()), true, false) == CpStatus::kTimeout);
  CHECK(stuck.bar.writes_to(kGrbmGfxCntl).back() == 0);
  CHECK(stuck.bar.writes_to(kCpHqdEopBaseAddr).empty());
  // A dead device.
  Rig dead(Chip::kNavi21);
  dead.bar.set_dead(true);
  CHECK(dead.cp->commit_kiq(q, ArrayView<const uint32_t>(m.data(), m.size()), true, false) == CpStatus::kDeviceLost);
  // Bad arguments.
  CHECK(rig.cp->commit_kiq(QueueLocation{1, 4, 0}, ArrayView<const uint32_t>(m.data(), m.size()), true, false) == CpStatus::kBadArgument);
  CHECK(rig.cp->commit_kiq(QueueLocation{1, 0, 4}, ArrayView<const uint32_t>(m.data(), m.size()), true, false) == CpStatus::kBadArgument);
  CHECK(rig.cp->commit_kiq(QueueLocation{0, 0, 0}, ArrayView<const uint32_t>(m.data(), m.size()), true, false) == CpStatus::kBadArgument);
  CHECK(rig.cp->commit_kiq(q, ArrayView<const uint32_t>(m.data(), 100), true, false) == CpStatus::kBadArgument);
}

void test_legacy_ring() {
  Rig rig(Chip::kNavi22);
  ac::AmdCoreRing& r0 = rig.gfx_ring(0);
  ac::AmdCoreRing& r1 = rig.gfx_ring(1);
  rig.bar.clear_log();
  CHECK(rig.cp->program_legacy_ring(0, r0) == CpStatus::kOk);
  const uint64_t ring0 = r0.gpu_address();
  const uint64_t rptr0 = r0.slot_address(r0.rptr_slot()), wptr0 = r0.slot_address(r0.wptr_slot());
  // RB_BUFSZ = log2(8192 / 8) = 10, RB_BLKSZ 8.
  const uint32_t cntl = 10u | (8u << 8);
  const struct {
    uint64_t offset;
    uint32_t value;
  } order[] = {
      {kGrbmGfxCntl, 0}, {kCpRbWptrDelay, 0}, {kCpRbVmid, 0}, {kCpRb0Cntl, cntl}, {kCpRb0Wptr, 0}, {kCpRb0WptrHi, 0},
      {kCpRb0RptrAddr, static_cast<uint32_t>(rptr0)}, {kCpRb0RptrAddrHi, static_cast<uint32_t>(rptr0 >> 32)},
      {kCpRbWptrPollAddrLo, static_cast<uint32_t>(wptr0)}, {kCpRbWptrPollAddrHi, static_cast<uint32_t>(wptr0 >> 32)},
      {kCpRb0Cntl, cntl}, {kCpRb0Base, static_cast<uint32_t>(ring0 >> 8)}, {kCpRb0BaseHi, static_cast<uint32_t>(ring0 >> 40)},
      {kCpRbDoorbellControl, (0x116u << 2) | (1u << 30)}, {kCpRbDoorbellRangeLower, 0x116u << 2}, {kCpRbDoorbellRangeUpper, 0xFFCu},
      {kCpRbActive, 1}, {kGrbmGfxCntl, 0},
  };
  uint64_t at = 0;
  bool first = true;
  for (const auto& o : order) {
    const uint64_t next = index_of_write(rig.bar, o.offset, o.value, first ? 0 : at + 1);
    if (next == ~uint64_t{0}) printf("  missing write 0x%llx = 0x%x\n", (unsigned long long)o.offset, o.value);
    CHECK(next != ~uint64_t{0});
    at = next;
    first = false;
  }
  CHECK(rig.time.total_delay_us() >= 1000);   // the 1 ms wait of step 5

  // Pipe 1: PIPEID 1 selected, the CP_RB1 registers, and pipe 0 selected again.
  rig.bar.clear_log();
  CHECK(rig.cp->program_legacy_ring(1, r1) == CpStatus::kOk);
  const std::vector<uint64_t> sel = rig.bar.writes_to(kGrbmGfxCntl);
  CHECK(sel.size() == 2 && sel[0] == AmdNavi2xGfx::grbm_cntl_value(0, 1, 0, 0) && sel[1] == 0);
  CHECK_EQ(rig.bar.writes_to(kCpRb1Cntl).size(), 2);
  CHECK_EQ(rig.bar.writes_to(kCpRb1Base).back(), r1.gpu_address() >> 8);
  CHECK_EQ(rig.bar.writes_to(kCpRb1BaseHi).back(), 0);
  CHECK_EQ(rig.bar.writes_to(kCpRb1RptrAddr).back(), static_cast<uint32_t>(r1.slot_address(r1.rptr_slot())));
  CHECK_EQ(rig.bar.writes_to(kCpRb1RptrAddrHi).back(), r1.slot_address(r1.rptr_slot()) >> 32);
  CHECK_EQ(rig.bar.writes_to(kCpRb1Wptr).back(), 0);
  CHECK_EQ(rig.bar.writes_to(kCpRb1WptrHi).back(), 0);
  CHECK_EQ(rig.bar.writes_to(kCpRbDoorbellRangeLower).back(), 0x118u << 2);
  CHECK_EQ(rig.bar.writes_to(kCpRb1Active).back(), 1);
  CHECK(rig.bar.writes_to(kCpRbActive).empty());
  CHECK(rig.bar.writes_to(kCpRb0Cntl).empty());

  // Without a doorbell: DOORBELL_EN cleared, no range.
  Rig nodb(Chip::kNavi22, 0, true, false);
  nodb.bar.poke(kCpRbDoorbellControl, (1u << 30) | 0x40u);
  CHECK(nodb.cp->program_legacy_ring(0, nodb.gfx_ring(0)) == CpStatus::kOk);
  CHECK_EQ(nodb.bar.writes_to(kCpRbDoorbellControl).back(), 0x40u);
  CHECK(nodb.bar.writes_to(kCpRbDoorbellRangeLower).empty());
  CHECK(rig.cp->program_legacy_ring(2, r0) == CpStatus::kBadArgument);
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Bring-up
// ------------------------------------------------------------------------------------------------------------------------------------

void test_start_mqd() {
  Rig rig(Chip::kNavi21, 4);
  CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
  CHECK(rig.cp->running());
  CHECK(rig.cp_model.errors.empty());
  for (const std::string& e : rig.cp_model.errors) printf("  model: %s\n", e.c_str());
  // 1. Halts, then the KIQ: ME 1, pipe 3, queue 1 (ring 3 is on pipe 3 queue 0): byte 0x39, then with bit 7.
  const std::vector<uint64_t> sched = rig.bar.writes_to(kRlcCpSchedulers);
  CHECK(sched.size() == 2 && (sched[0] & 0xFF) == 0x39 && (sched[1] & 0xFF) == 0xB9);
  CHECK(index_of_write(rig.bar, kCpMecCntl, 0x50000000u) < index_of_offset(rig.bar, kRlcCpSchedulers));
  CHECK(index_of_write(rig.bar, kCpMeCntl, 0x15000000u) < index_of_offset(rig.bar, kRlcCpSchedulers));
  // 2. Compute released before the KIQ commit; graphics released after it.
  const uint64_t commit = index_of_write(rig.bar, kCpHqdActive, 1);
  CHECK(index_of_write(rig.bar, kCpMecCntl, 0) < commit);
  CHECK(index_of_write(rig.bar, kCpMeCntl, 0) > commit);
  CHECK(rig.cp_model.kiq_ready);
  // The KIQ's MQD and its backup.
  const ArrayView<uint32_t> kiq_mqd = rig.config.kiq.memory.mqd;
  CHECK_EQ(kiq_mqd[kCmActive], 1);
  CHECK_EQ(kiq_mqd[kCmDoorbell], 1u << 30);
  CHECK(memcmp(kiq_mqd.data(), rig.backups[0].data(), 2048) == 0);
  // 4. SET_RESOURCES first: mask bits 0, 4, 8, 12 (rings 0-3 on pipes 0-3, queue 0) and the cleaner shader address >> 8.
  CHECK(!rig.cp_model.events.empty() && rig.cp_model.events[0] == "SET_RESOURCES");
  const std::vector<uint32_t>& sr = rig.cp_model.set_resources_words;
  CHECK(sr.size() == 7 && sr[1] == 0x1111u && sr[2] == 0 && sr[3] == static_cast<uint32_t>(FakeAmdNavi2xCp::gpu_of(0xF000) >> 8) &&
        sr[4] == static_cast<uint32_t>(FakeAmdNavi2xCp::gpu_of(0xF000) >> 40));
  // MAP_QUEUES: four compute queues, then both graphics queues.
  const std::vector<std::string> expected = {"SET_RESOURCES", "MAP compute0", "MAP compute1", "MAP compute2", "MAP compute3", "MAP gfx0",
                                             "MAP gfx1"};
  CHECK(rig.cp_model.events == expected);
  CHECK_EQ(rig.cp_model.mapped.size(), 6);
  if (rig.cp_model.mapped.size() == 6) {
    for (uint32_t i = 0; i < 4; ++i) {
      const FakeAmdNavi2xCp::Mapping& m = rig.cp_model.mapped[i];
      // QUEUE << 13, PIPE << 16, ME 0 (ME 1) << 18, ENGINE_SEL 0, NUM_QUEUES 1 << 29.
      CHECK_EQ(m.dword1, (i << 16) | (1u << 29));
      CHECK_EQ(m.doorbell_dword, cp_doorbell_slot(3 + i) << 2);
      CHECK_EQ(m.mqd, rig.config.compute[i].memory.mqd_gpu);
      CHECK_EQ(m.wptr, rig.compute_ring(i).slot_address(rig.compute_ring(i).wptr_slot()));
    }
    for (uint32_t p = 0; p < 2; ++p) {
      const FakeAmdNavi2xCp::Mapping& m = rig.cp_model.mapped[4 + p];
      CHECK_EQ(m.dword1, (p << 16) | (4u << 26) | (1u << 29));
      CHECK_EQ(m.doorbell_dword, cp_doorbell_slot(kGfxDoorbells[p]) << 2);
    }
  }
  // High priority on compute ring 0 only.
  CHECK_EQ(rig.config.compute[0].memory.mqd[kCmQueuePrio], 15);
  CHECK_EQ(rig.config.compute[1].memory.mqd[kCmQueuePrio], 0);
  CHECK_EQ(rig.config.compute[0].memory.mqd[kCmActive], 0);
  CHECK(memcmp(rig.config.gfx[1].memory.mqd.data(), rig.backups[2].data(), 2048) == 0);
  CHECK(memcmp(rig.config.compute[3].memory.mqd.data(), rig.backups[6].data(), 2048) == 0);
  // 6. Clear state on ring 0 after CP_MAX_CONTEXT = 7 and CP_DEVICE_ID = 1; CLEAR_STATE alone on ring 1.
  CHECK(rig.cp_model.max_context_before_clear);
  const std::vector<std::string> g0 = rig.cp_model.opcodes("gfx0");
  CHECK(g0.size() >= 15 && g0[0] == "PREAMBLE_CNTL" && g0[1] == "CONTEXT_CONTROL" && g0[2] == "SET_CONTEXT_REG");
  uint32_t extents = 0;
  for (const std::string& s : g0) extents += s == "SET_CONTEXT_REG";
  CHECK_EQ(extents, 9);   // eight extents and PA_SC_TILE_STEERING_OVERRIDE
  const auto at = [&](const std::string& name) {
    for (size_t i = 0; i < g0.size(); ++i)
      if (g0[i] == name) return i;
    return g0.size();
  };
  CHECK(at("CLEAR_STATE") + 1 == at("SET_BASE"));
  CHECK(rig.cp_model.context_registers.count(kPaScTileSteeringOverride) == 1 && rig.cp_model.context_registers[kPaScTileSteeringOverride] == 0);
  if (FakeAmdNavi2xCp::Queue* g = rig.cp_model.queue("gfx0")) {
    for (const FakeAmdNavi2xCp::Packet& p : g->packets) {
      if (p.opcode == 0x11) CHECK(p.body.size() == 3 && p.body[0] == 3 && p.body[1] == 0x8000 && p.body[2] == 0x8000);
    }
  }
  const std::vector<std::string> g1 = rig.cp_model.opcodes("gfx1");
  CHECK(g1.size() >= 1 && g1[0] == "CLEAR_STATE");
  // 7. Every ring tested: one SET_UCONFIG_REG of SCRATCH_REG0 on each.
  for (const char* name : {"kiq", "gfx0", "gfx1", "compute0", "compute1", "compute2", "compute3"}) {
    const std::vector<std::string> ops = rig.cp_model.opcodes(name);
    uint32_t tests = 0;
    for (const std::string& s : ops) tests += s == "SET_UCONFIG_REG";
    CHECK_EQ(tests, 1);
  }
  CHECK_EQ(rig.bar.peek(kScratchReg0), kRingTestNew);
  CHECK(rig.kiq_ring().ready() && rig.gfx_ring(0).ready() && rig.gfx_ring(1).ready() && rig.compute_ring(3).ready());
  CHECK_EQ(rig.bar.peek(kCpMaxContext), 7);
  CHECK_EQ(rig.bar.peek(kCpDeviceId), 1);

  // A full eight-ring start: the KIQ on queue 2, mask bits 0-7 of queues 0 and 1.
  Rig eight(Chip::kNavi23, 8);
  CHECK(eight.cp->start(eight.config) == CpStatus::kOk);
  CHECK_EQ(eight.bar.writes_to(kRlcCpSchedulers)[0] & 0xFF, 0x3A);
  CHECK_EQ(eight.cp_model.set_resources_words[1], 0x3333u);
  CHECK_EQ(eight.cp_model.mapped.size(), 10);
  // One graphics ring, no compute ring, no cleaner shader.
  Rig one(Chip::kNavi24, 0);
  one.config.gfx_rings = 1;
  one.config.cleaner_shader_gpu = 0;
  CHECK(one.cp->start(one.config) == CpStatus::kOk);
  CHECK(one.cp_model.set_resources_words[1] == 0 && one.cp_model.set_resources_words[3] == 0);
  CHECK_EQ(one.cp_model.mapped.size(), 1);
  CHECK_EQ(one.bar.writes_to(kRlcCpSchedulers)[0] & 0xFF, 0x38);
  CHECK(one.cp_model.queue("gfx1") == nullptr);
}

void test_start_legacy() {
  Rig rig(Chip::kRembrandt, 2, true);
  CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
  CHECK(rig.cp_model.errors.empty());
  const std::vector<std::string> expected = {"SET_RESOURCES", "MAP compute0", "MAP compute1"};
  CHECK(rig.cp_model.events == expected);
  CHECK_EQ(rig.bar.writes_to(kCpRbActive).back(), 1);
  CHECK_EQ(rig.bar.writes_to(kCpRb1Active).back(), 1);
  CHECK(rig.cp_model.max_context_before_clear);
  CHECK(rig.gfx_ring(0).ready() && rig.gfx_ring(1).ready());
  // Legacy rings through CP_RBn_WPTR instead of doorbells.
  Rig reg(Chip::kVanGogh, 1, true, false);
  CHECK(reg.cp->start(reg.config) == CpStatus::kOk);
  CHECK(reg.cp_model.errors.empty());
  CHECK(!reg.bar.writes_to(kCpRb0Wptr).empty());
  CHECK(reg.gfx_ring(0).ready() && reg.gfx_ring(1).ready());
  // A legacy ring whose write-pointer register is not CP_RBn_WPTR is refused.
  Rig wrong(Chip::kVanGogh, 1, true, false);
  wrong.config.gfx[0] = wrong.config.gfx[1];
  CHECK(wrong.cp->start(wrong.config) == CpStatus::kBadArgument);
}

void test_start_refusals() {
  auto refused = [](auto change) {
    Rig rig(Chip::kNavi21, 2);
    change(rig);
    rig.bar.clear_log();
    const CpStatus s = rig.cp->start(rig.config);
    return s == CpStatus::kBadArgument && rig.bar.writes().empty() && !rig.cp->running();
  };
  CHECK(refused([](Rig& r) { r.config.gfx_rings = 0; }));
  CHECK(refused([](Rig& r) { r.config.gfx_rings = 3; }));
  CHECK(refused([](Rig& r) { r.config.compute_rings = 9; }));
  CHECK(refused([](Rig& r) { r.config.cleaner_shader_gpu = 0x1080; }));
  CHECK(refused([](Rig& r) { r.config.kiq.ring = nullptr; }));
  CHECK(refused([](Rig& r) { r.config.kiq = r.config.compute[0]; }));                 // wrong ring type
  CHECK(refused([](Rig& r) { r.config.compute[0] = r.config.compute[1]; }));          // wrong doorbell for ring 0
  CHECK(refused([](Rig& r) { r.config.compute[1].memory.mqd_gpu += 0x100; }));
  CHECK(refused([](Rig& r) { r.config.compute[1].memory.eop_gpu += 0x10; }));
  CHECK(refused([](Rig& r) { r.config.compute[1].memory.eop_gpu = 0; }));
  CHECK(refused([](Rig& r) { r.config.gfx[1].memory.backup = ArrayView<uint32_t>(); }));
  CHECK(refused([](Rig& r) { r.config.gfx[0] = r.config.gfx[1]; }));
  CHECK(refused([](Rig& r) { r.gfx_ring(1).set_ready(false); }));
}

void test_start_failures() {
  // A compute ring that never runs: its ring test fails, it is marked not ready, the others work.
  {
    Rig rig(Chip::kNavi21, 4);
    rig.cp_model.hang.push_back("compute2");
    CHECK(rig.cp->start(rig.config) == CpStatus::kRingTestFailed);
    CHECK(!rig.compute_ring(2).ready());
    CHECK(rig.compute_ring(3).ready() && rig.gfx_ring(0).ready() && rig.kiq_ring().ready());
    CHECK(rig.cp->running());
  }
  // A KIQ that never answers: SET_RESOURCES fails, nothing is mapped.
  {
    Rig rig(Chip::kNavi21, 4);
    rig.cp_model.hang.push_back("kiq");
    CHECK(rig.cp->start(rig.config) == CpStatus::kKiqFailed);
    CHECK(rig.cp_model.mapped.empty());
    CHECK(!rig.cp->running());
    // Rolled back: both engines halted again and no ring offered.
    CHECK_EQ(rig.bar.peek(kCpMecCntl) & 0x50000000u, 0x50000000u);
    CHECK_EQ(rig.bar.peek(kCpMeCntl) & 0x15000000u, 0x15000000u);
    CHECK(!rig.kiq_ring().ready() && !rig.gfx_ring(0).ready() && !rig.compute_ring(0).ready());
  }
  // CP_STAT never 0 after the graphics release.
  {
    Rig rig(Chip::kNavi21, 1);
    rig.bar.poke(kCpStat, 0x80000000u);
    CHECK(rig.cp->start(rig.config) == CpStatus::kTimeout);
    CHECK(rig.cp_model.events.empty());
    CHECK_EQ(rig.bar.peek(kCpMeCntl) & 0x15000000u, 0x15000000u);
    CHECK(!rig.cp->running());
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------
// IB test, preemption, stop
// ------------------------------------------------------------------------------------------------------------------------------------

void test_ib_test() {
  Rig rig(Chip::kNavi21, 2);
  CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
  IbTestMemory m;
  m.slot = rig.words(kSlotWord, 1);
  m.slot_gpu = FakeAmdNavi2xCp::gpu_of(kSlotWord);
  m.ib = rig.words(kIbWord, 16);
  m.ib_gpu = FakeAmdNavi2xCp::gpu_of(kIbWord);
  for (uint32_t which = 0; which < 2; ++which) {
    ac::AmdCoreRing& ring = which == 0 ? rig.gfx_ring(0) : rig.compute_ring(1);
    ac::AmdCoreFences fences(rig.writeback, ring.fence_slot(), 2, rig.time);
    CHECK(rig.cp->ib_test(ring, fences, m) == CpStatus::kOk);
    CHECK_EQ(m.slot[0], kRingTestNew);
    // The IB: WRITE_DATA (count 3) to memory with WR_CONFIRM, then padding to 8 words.
    CHECK_EQ(m.ib[0], 0xC0033700u);
    CHECK_EQ(m.ib[1], (5u << 8) | (1u << 20));
    CHECK_EQ(m.ib[2], static_cast<uint32_t>(m.slot_gpu));
    CHECK_EQ(m.ib[3], static_cast<uint32_t>(m.slot_gpu >> 32));
    CHECK_EQ(m.ib[4], kRingTestNew);
    CHECK_EQ(m.ib[5], 0xFFFF1000u);
    CHECK_EQ(m.ib[7], 0xFFFF1000u);
    const std::vector<std::string> ops = rig.cp_model.opcodes(which == 0 ? "gfx0" : "compute1");
    CHECK(ops.size() >= 3 && ops[ops.size() - 3] == "INDIRECT_BUFFER" && ops[ops.size() - 2] == "WRITE_DATA" && ops.back() == "RELEASE_MEM");
  }
  // The compute ring's INDIRECT_BUFFER has VALID (bit 23).
  if (FakeAmdNavi2xCp::Queue* q = rig.cp_model.queue("compute1")) {
    for (const FakeAmdNavi2xCp::Packet& p : q->packets)
      if (p.opcode == 0x3F) CHECK_EQ(p.body[2], 8u | (1u << 23));
  }
  // The write does not arrive: the fence comes, the slot still holds the old value.
  {
    rig.cp_model.ignore_ib_writes = true;
    ac::AmdCoreFences fences(rig.writeback, rig.gfx_ring(1).fence_slot(), 2, rig.time);
    CHECK(rig.cp->ib_test(rig.gfx_ring(1), fences, m) == CpStatus::kIbTestFailed);
    rig.cp_model.ignore_ib_writes = false;
  }
  // No fence: time-out.
  {
    rig.cp_model.ignore_fences = true;
    ac::AmdCoreFences fences(rig.writeback, rig.compute_ring(0).fence_slot(), 2, rig.time);
    CHECK(rig.cp->ib_test(rig.compute_ring(0), fences, m, 1000) == CpStatus::kTimeout);
    rig.cp_model.ignore_fences = false;
  }
  // Refusals.
  ac::AmdCoreFences fences(rig.writeback, rig.gfx_ring(0).fence_slot(), 2, rig.time);
  IbTestMemory bad = m;
  bad.ib_gpu += 0x40;
  CHECK(rig.cp->ib_test(rig.gfx_ring(0), fences, bad) == CpStatus::kBadArgument);
  bad = m;
  bad.ib = rig.words(kIbWord, 7);
  CHECK(rig.cp->ib_test(rig.gfx_ring(0), fences, bad) == CpStatus::kBadArgument);
  rig.compute_ring(1).set_ready(false);
  CHECK(rig.cp->ib_test(rig.compute_ring(1), fences, m) == CpStatus::kNotRunning);
}

void test_preempt() {
  Rig rig(Chip::kNavi22, 1);
  ArrayView<uint32_t> slot = rig.words(kSlotWord + 8, 1);
  const uint64_t gpu = FakeAmdNavi2xCp::gpu_of(kSlotWord + 8);
  CHECK(rig.cp->preempt_gfx(0, slot, gpu, 5) == CpStatus::kNotRunning);
  CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
  CHECK(rig.cp->preempt_gfx(1, slot, gpu, 0x1234) == CpStatus::kOk);
  CHECK_EQ(slot[0], 0x1234u);
  CHECK(!rig.cp_model.unmapped.empty());
  if (!rig.cp_model.unmapped.empty()) {
    const std::vector<uint32_t>& u = rig.cp_model.unmapped.back();
    // ACTION 3, ENGINE_SEL 4, NUM_QUEUES 1; doorbell slot << 2; fence address and value.
    CHECK_EQ(u[0], 3u | (4u << 26) | (1u << 29));
    CHECK_EQ(u[1], 0x118u << 2);
    CHECK_EQ(u[2], static_cast<uint32_t>(gpu));
    CHECK_EQ(u[4], 0x1234u);
  }
  rig.cp_model.unmap_writes_fence = false;
  CHECK(rig.cp->preempt_gfx(0, slot, gpu, 0x99) == CpStatus::kTimeout);
  CHECK(rig.cp->preempt_gfx(2, slot, gpu, 1) == CpStatus::kBadArgument);
  CHECK(rig.cp->preempt_gfx(0, slot, gpu + 2, 1) == CpStatus::kBadArgument);
  Rig legacy(Chip::kNavi22, 1, true);
  CHECK(legacy.cp->start(legacy.config) == CpStatus::kOk);
  CHECK(legacy.cp->preempt_gfx(0, slot, gpu, 1) == CpStatus::kBadArgument);
}

struct Hooks final : ICpShutdownHooks {
  explicit Hooks(FakeAmdNavi2xCp& m) : model(m) {}
  bool ungate_power() override {
    model.events.push_back("ungate");
    return result;
  }
  FakeAmdNavi2xCp& model;
  bool result = true;
};

void test_stop() {
  // Van Gogh: un-gate, then the queues (compute reset, graphics preempt), then the halts.
  {
    Rig rig(Chip::kVanGogh, 2);
    CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
    CHECK(rig.cp->stop(nullptr) == CpStatus::kBadArgument);
    CHECK(rig.cp->running());
    Hooks hooks(rig.cp_model);
    rig.cp_model.events.clear();
    rig.bar.clear_log();
    CHECK(rig.cp->stop(&hooks) == CpStatus::kOk);
    const std::vector<std::string> expected = {"ungate", "UNMAP 1", "UNMAP 1", "UNMAP 0", "UNMAP 0"};
    CHECK(rig.cp_model.events == expected);
    CHECK(!rig.cp->running());
    CHECK(!rig.compute_ring(0).ready() && !rig.gfx_ring(1).ready() && !rig.kiq_ring().ready());
    CHECK_EQ(rig.bar.writes_to(kCpMecCntl).back(), 0x50000000u);
    CHECK_EQ(rig.bar.writes_to(kCpMeCntl).back() & 0x15000000u, 0x15000000u);
    CHECK(rig.cp->stop(&hooks) == CpStatus::kNotRunning);
  }
  // A failed un-gate is reported, the stop still goes on.
  {
    Rig rig(Chip::kVanGogh, 1);
    CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
    Hooks hooks(rig.cp_model);
    hooks.result = false;
    CHECK(rig.cp->stop(&hooks) == CpStatus::kTimeout);
    CHECK(!rig.cp->running());
  }
  // Navi 21: no hooks needed; legacy rings are deactivated by register.
  {
    Rig rig(Chip::kNavi21, 1, true);
    CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
    rig.cp_model.events.clear();
    CHECK(rig.cp->stop(nullptr) == CpStatus::kOk);
    const std::vector<std::string> expected = {"UNMAP 1"};
    CHECK(rig.cp_model.events == expected);
    CHECK_EQ(rig.bar.writes_to(kCpRbActive).back(), 0);
    CHECK_EQ(rig.bar.writes_to(kCpRb1Active).back(), 0);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Register access through a ring
// ------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kGcBases[3] = {0x1260, 0xA000, 0x1C000};
constexpr uint32_t kMm23Bases[3] = {0x13200, 0x1A000, 0};

void test_hdp_flush() {
  std::vector<uint32_t> b(32, 0);
  ac::AmdCorePm4Writer w(ArrayView<uint32_t>(b.data(), b.size()), ac::CpGeneration::kGfx10);
  emit_hdp_flush(w, CpRingKind::kGfx, QueueLocation{0, 1, 0}, 0x0E26, 0x0E27);
  emit_hdp_flush(w, CpRingKind::kCompute, QueueLocation{1, 2, 0}, 0x0E26, 0x0E27);
  emit_hdp_flush(w, CpRingKind::kKiq, QueueLocation{1, 3, 0}, 0x0E26, 0x0E27);
  CHECK(w.ok());
  CHECK_EQ(w.written(), 21);
  // WAIT_REG_MEM (count 5): FUNCTION 3, OPERATION 1 << 6, ENGINE PFP 1 << 8; address 0 = request, address 1 = done; ref = mask; 0x20.
  CHECK_EQ(b[0], 0xC0053C00u);
  CHECK_EQ(b[1], 0x143u);
  CHECK_EQ(b[2], 0x0E26u);
  CHECK_EQ(b[3], 0x0E27u);
  CHECK_EQ(b[4], 0x2u);
  CHECK_EQ(b[5], 0x2u);
  CHECK_EQ(b[6], 0x20u);
  CHECK_EQ(b[8], 0x43u);   // ME on compute
  CHECK_EQ(b[11], 0x10u);
  CHECK_EQ(b[12], 0x10u);
  CHECK_EQ(b[18], 0x200u);
}

void test_vm_flush() {
  Rig rig(Chip::kNavi21);
  // GFXHUB 2.1, VMID 5, engine 3, graphics ring.
  {
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    std::vector<uint32_t> b(64, 0);
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(b.data(), b.size()), ac::CpGeneration::kGfx10);
    const uint64_t pde = 0x0000123456789001ull;
    CHECK(emit_vm_flush(w, hub, 5, 3, pde, CpRingKind::kGfx));
    CHECK_EQ(w.written(), 5 + 5 + 7 + 2);
    // WRITE_DATA of CONTEXT5 base LO (0xA31C / 4 + 5 * 2), PFP with WR_CONFIRM.
    CHECK_EQ(b[0], 0xC0033700u);
    CHECK_EQ(b[1], (1u << 30) | (1u << 20));
    CHECK_EQ(b[2], 0xA31Cu / 4 + 10);
    CHECK_EQ(b[4], 0x56789001u);
    CHECK_EQ(b[7], 0xA320u / 4 + 10);
    CHECK_EQ(b[9], 0x1234u);
    // Request on engine 3 (0xA1FC / 4 + 3), acknowledge (0xA244 / 4 + 3), value 0x00F80000 | 1 << 5, mask 1 << 5.
    CHECK_EQ(b[10], 0xC0053C00u);
    CHECK_EQ(b[11], 0x143u);
    CHECK_EQ(b[12], 0xA1FCu / 4 + 3);
    CHECK_EQ(b[13], 0xA244u / 4 + 3);
    CHECK_EQ(b[14], 0x00F80020u);
    CHECK_EQ(b[15], 0x20u);
    CHECK_EQ(b[17], 0xC0004200u);   // PFP_SYNC_ME
  }
  // MMHUB 2.3 from a compute ring: semaphore first and last, 8-word strides.
  {
    AmdNavi2xHub hub(rig.mmio, mmhub23_regs(), kMm23Bases);
    std::vector<uint32_t> b(64, 0);
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(b.data(), b.size()), ac::CpGeneration::kGfx10);
    CHECK(emit_vm_flush(w, hub, 3, 5, 0x1000, CpRingKind::kCompute));
    CHECK_EQ(w.written(), 7 + 5 + 5 + 7 + 5);
    CHECK_EQ(b[0], 0xC0053C00u);
    CHECK_EQ(b[1], 0x3u);            // wait register, equal, ME
    CHECK_EQ(b[2], 0x1AA00u + 40);   // ENG5_SEM
    CHECK_EQ(b[4], 1u);
    CHECK_EQ(b[5], 1u);
    CHECK_EQ(b[8], 1u << 20);        // WRITE_DATA on compute: ME with WR_CONFIRM
    CHECK_EQ(b[9], 0x1A940u + 24);   // CONTEXT3 base LO
    CHECK_EQ(b[14], 0x1A941u + 24);
    CHECK_EQ(b[19], 0x1AA01u + 40);
    CHECK_EQ(b[20], 0x1AA02u + 40);
    CHECK_EQ(b[21], 0x00F80008u);
    CHECK_EQ(b[24], 0xC0033700u);
    CHECK_EQ(b[25], 1u << 20);
    CHECK_EQ(b[26], 0x1AA00u + 40);  // the semaphore given back
    CHECK_EQ(b[28], 0u);
  }
  // Refusals leave the writer failed.
  AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
  for (int which = 0; which < 4; ++which) {
    std::vector<uint32_t> b(64, 0);
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(b.data(), b.size()), ac::CpGeneration::kGfx10);
    const uint32_t vmid = which == 0 ? 16 : 1;
    const uint32_t engine = which == 1 ? 17 : 0;
    const uint64_t pde = which == 2 ? (uint64_t{1} << 48) : which == 3 ? 0x1002 : 0x1000;
    CHECK(!emit_vm_flush(w, hub, vmid, engine, pde, CpRingKind::kGfx));
    CHECK(!w.ok());
    CHECK_EQ(b[0], 0);
  }
  const uint32_t no_bases[3] = {0, 0, 0};
  AmdNavi2xHub unplaced(rig.mmio, mmhub23_regs(), no_bases);
  std::vector<uint32_t> b(64, 0);
  ac::AmdCorePm4Writer w(ArrayView<uint32_t>(b.data(), b.size()), ac::CpGeneration::kGfx10);
  CHECK(!emit_vm_flush(w, unplaced, 1, 0, 0x1000, CpRingKind::kCompute));
}

void test_kiq_flush() {
  Rig rig(Chip::kNavi21, 1);
  CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
  AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
  CHECK(kiq_flush_hub(*rig.kiq, hub, 7) == ac::KiqStatus::kOk);
  FakeAmdNavi2xCp::Queue* q = rig.cp_model.queue("kiq");
  CHECK(q != nullptr);
  bool found = false;
  if (q != nullptr) {
    for (const FakeAmdNavi2xCp::Packet& p : q->packets) {
      if (p.opcode != 0x3C) continue;
      found = p.body[0] == 0x43u && p.body[1] == 0xA240u / 4 && p.body[2] == 0xA288u / 4 && p.body[3] == 0x00F80080u && p.body[4] == 0x80u;
    }
  }
  CHECK(found);
  // The model writes the request register as the packet says.
  CHECK_EQ(rig.bar.peek(0xA240), 0x00F80080u);
  CHECK(kiq_flush_hub(*rig.kiq, hub, 16) == ac::KiqStatus::kBadRequest);
}


// ------------------------------------------------------------------------------------------------------------------------------------
// Virtual-function register access (7.6, AmdgpuCore.md 6.7)
// ------------------------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kScratch0 = 0x30100, kScratch1 = 0x30104, kScratch2 = 0x30108, kSpareInt0 = 0x3B294, kSpareInt = 0x3B330;
constexpr uint32_t kExclusiveVf = ac::sriov_cap::kIovEnabled | ac::sriov_cap::kIsVf;

// The RLC side of RLCG: a write of 1 to the spare interrupt completes the request (offset bits of SCRATCH_REG1 cleared, `status` in
// bits 27:24, a read's data in SCRATCH_REG0).
void rlc_model(Rig& rig, uint64_t spare, uint32_t status = 0, uint32_t data = 0x600DF00Du, bool answer = true) {
  RegisterModel* bar = &rig.bar;
  rig.bar.define(spare).on_write([=](uint64_t v) {
    if (v != 1 || !answer) return;
    const uint32_t request = static_cast<uint32_t>(bar->peek(kScratch1));
    if ((request >> 28) == 1) bar->poke(kScratch0, data);
    bar->poke(kScratch1, (request & ~0xFFFFFu & ~0xF0000000u) | status);
  });
}

void test_vf_access() {
  const uint32_t reg = 0x0C824 / 4;   // CP_MQD_BASE_ADDR
  // Bare metal: direct, and no RLC registers.
  {
    Rig rig(Chip::kNavi21);
    AmdNavi2xVfAccess vf(rig.gfx, IpVersion{10, 3, 0}, VfAccessConfig{});
    CHECK(!vf.rlcg_available());
    CHECK(vf.write(reg, 0x1234, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.peek(0x0C824), 0x1234);
    uint32_t v = 0;
    CHECK(vf.read(reg, &v, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(v, 0x1234);
    CHECK(rig.bar.writes_to(kSpareInt0).empty());
  }
  // Navi 21 VF with exclusive access and GC through the RLC: RLC_SPARE_INT_0.
  {
    Rig rig(Chip::kNavi21);
    rlc_model(rig, kSpareInt0);
    VfAccessConfig c;
    c.caps = kExclusiveVf;
    c.features = ac::reg_access_feature::kGcThroughRlc | ac::reg_access_feature::kMmhubThroughRlc;
    c.host_supports_rlcg = true;
    AmdNavi2xVfAccess vf(rig.gfx, IpVersion{10, 3, 0}, c);
    CHECK(vf.rlcg_available());
    CHECK_EQ(vf.rlcg_registers().spare_int, kSpareInt0 / 4);
    CHECK(vf.write(reg, 0xABCD, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.writes_to(kScratch0).back(), 0xABCD);
    CHECK_EQ(rig.bar.writes_to(kScratch1).back(), reg);          // command 0 (GC write) in bits 31:28
    CHECK_EQ(rig.bar.writes_to(kSpareInt0).back(), 1);
    CHECK(rig.bar.writes_to(kSpareInt).empty());
    CHECK(rig.bar.writes_to(0x0C824).empty());                  // never written directly
    uint32_t v = 0;
    CHECK(vf.read(reg, &v, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(v, 0x600DF00Du);
    CHECK_EQ(rig.bar.writes_to(kScratch1).back(), reg | (1u << 28));
    // A marked MMHUB write: command 2.
    CHECK(vf.write(0x1AA00, 7, ac::RegisterClass::kMmhub, true) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.writes_to(kScratch1).back(), 0x1AA00u | (2u << 28));
    // GRBM_GFX_CNTL goes to SCRATCH_REG2 with no handshake.
    const uint64_t spares = rig.bar.writes_to(kSpareInt0).size();
    CHECK(vf.write(0x08088 / 4, 0x14, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.writes_to(kScratch2).back(), 0x14);
    CHECK_EQ(rig.bar.writes_to(kSpareInt0).size(), spares);
    // Other registers stay direct.
    CHECK(vf.write(0x0378C / 4, 5, ac::RegisterClass::kOther) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.peek(0x0378C), 5);
    // An offset beyond 20 bits.
    CHECK(vf.write(0x100000, 1, ac::RegisterClass::kGc) == VfAccessStatus::kBadRequest);
  }
  // Navi 22 (GC 10.3.2) uses RLC_SPARE_INT.
  {
    Rig rig(Chip::kNavi22);
    rlc_model(rig, kSpareInt);
    VfAccessConfig c;
    c.caps = kExclusiveVf;
    c.features = ac::reg_access_feature::kGcThroughRlc;
    c.host_supports_rlcg = true;
    AmdNavi2xVfAccess vf(rig.gfx, IpVersion{10, 3, 2}, c);
    CHECK(vf.rlcg_available());
    CHECK(vf.write(reg, 1, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.writes_to(kSpareInt).back(), 1);
    CHECK(rig.bar.writes_to(kSpareInt0).empty());
  }
  // The RLC's failures: an error status, and no answer.
  {
    Rig rig(Chip::kNavi21);
    rlc_model(rig, kSpareInt0, 0x04000000u);
    VfAccessConfig c;
    c.caps = kExclusiveVf;
    c.features = ac::reg_access_feature::kGcThroughRlc;
    c.host_supports_rlcg = true;
    AmdNavi2xVfAccess vf(rig.gfx, IpVersion{10, 3, 0}, c);
    CHECK(vf.write(reg, 1, ac::RegisterClass::kGc) == VfAccessStatus::kRlcFailed);
    Rig quiet(Chip::kNavi21);
    rlc_model(quiet, kSpareInt0, 0, 0, false);
    AmdNavi2xVfAccess vf2(quiet.gfx, IpVersion{10, 3, 0}, c);
    uint32_t v = 0;
    CHECK(vf2.read(reg, &v, ac::RegisterClass::kGc) == VfAccessStatus::kRlcFailed);
  }
  // A host without RLCG: a marked GC write stays direct.
  {
    Rig rig(Chip::kNavi21);
    VfAccessConfig c;
    c.caps = kExclusiveVf;
    c.features = ac::reg_access_feature::kGcThroughRlc;
    AmdNavi2xVfAccess vf(rig.gfx, IpVersion{10, 3, 0}, c);
    CHECK(!vf.rlcg_available());
    CHECK(vf.write(reg, 9, ac::RegisterClass::kGc, true) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.peek(0x0C824), 9);
  }
  // Runtime mode: through the KIQ (WRITE_DATA and COPY_DATA on the KIQ ring); without a KIQ it is refused.
  {
    Rig rig(Chip::kNavi21, 1);
    CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
    VfAccessConfig c;
    c.caps = kExclusiveVf | ac::sriov_cap::kRuntime;
    c.host_supports_rlcg = true;
    AmdNavi2xVfAccess vf(rig.gfx, IpVersion{10, 3, 0}, c);
    CHECK(vf.write(reg, 3, ac::RegisterClass::kGc) == VfAccessStatus::kNoKiq);
    vf.set_kiq(rig.kiq.get());
    rig.bar.clear_log();
    CHECK(vf.write(reg, 0x77, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(rig.bar.peek(0x0C824), 0x77);
    rig.bar.poke(0x0C828, 0x88);
    uint32_t v = 0;
    CHECK(vf.read(0x0C828 / 4, &v, ac::RegisterClass::kGc) == VfAccessStatus::kOk);
    CHECK_EQ(v, 0x88);
    const std::vector<std::string> ops = rig.cp_model.opcodes("kiq");
    CHECK(ops.size() >= 4 && ops[ops.size() - 4] == "WRITE_DATA" && ops[ops.size() - 2] == "COPY_DATA");
    // Exclusive access taken again: back to the RLC table.
    vf.set_caps(kExclusiveVf);
    CHECK(vf.route(ac::RegisterClass::kGc, true, true).path == ac::VfPath::kRlc);
  }
  CHECK(strcmp(vf_access_status_name(VfAccessStatus::kNoKiq), "no KIQ") == 0);
}


// ------------------------------------------------------------------------------------------------------------------------------------
// Graphics power gating (15.4)
// ------------------------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kRlcCntl = 0x3B000, kRlcSafeMode = 0x3B280, kRlcPgCntl = 0x3B10C, kRlcPgDelay3 = 0x3B1E0;

struct Gfxoff final : IGfxoffControl {
  explicit Gfxoff(RegisterModel& b) : bar(b) {}
  bool set_gfxoff_allowed(bool allow) override {
    std::lock_guard<std::mutex> g(lock);
    // The order the RLC sees: the PG enable bit at the time of the vote.
    votes.push_back({allow, static_cast<uint32_t>(bar.peek(kRlcPgCntl) & 1)});
    return accept;
  }
  struct Vote {
    bool allow;
    uint32_t pg_enable;
  };
  RegisterModel& bar;
  std::mutex lock;
  std::vector<Vote> votes;
  bool accept = true;
};

void safe_mode_model(Rig& rig, bool answer = true) {
  RegisterModel* bar = &rig.bar;
  rig.bar.poke(kRlcCntl, 1);   // RLC_ENABLE_F32
  rig.bar.define(kRlcSafeMode).on_write([=](uint64_t v) {
    if (answer) bar->poke(kRlcSafeMode, v & ~uint64_t{1});
  });
}

void test_power_gating() {
  // Van Gogh: gate in safe mode, then allow GFXOFF; un-gate: disallow first, then clear the bit in safe mode.
  {
    Rig rig(Chip::kVanGogh);
    safe_mode_model(rig);
    Gfxoff smu(rig.bar);
    AmdNavi2xGfxPower power(rig.gfx, smu);
    CHECK(power.rlc_power_gating());
    rig.bar.poke(kRlcPgCntl, 0x10);   // GFX_PIPELINE_PG_ENABLE stays
    rig.bar.clear_log();
    CHECK(power.set_gating(true) == PowerGatingStatus::kOk);
    CHECK(power.gated());
    CHECK_EQ(rig.bar.peek(kRlcPgCntl), 0x11);
    CHECK_EQ(rig.bar.peek(kRlcPgDelay3), 0x4E20);
    const uint64_t enter = index_of_write(rig.bar, kRlcSafeMode, 3);
    const uint64_t exit = index_of_write(rig.bar, kRlcSafeMode, 1);
    CHECK(enter < index_of_offset(rig.bar, kRlcPgCntl) && index_of_offset(rig.bar, kRlcPgDelay3) < exit);
    CHECK(smu.votes.size() == 1 && smu.votes[0].allow && smu.votes[0].pg_enable == 1);
    rig.bar.clear_log();
    CHECK(power.ungate_power());
    CHECK(!power.gated());
    CHECK_EQ(rig.bar.peek(kRlcPgCntl), 0x10);
    CHECK(smu.votes.size() == 2 && !smu.votes[1].allow && smu.votes[1].pg_enable == 1);   // disallowed while still gated
    CHECK(rig.bar.writes_to(kRlcPgDelay3).empty());
    // The SMU refuses the un-gate vote: the RLC gating is left alone.
    smu.accept = false;
    CHECK(power.set_gating(true) == PowerGatingStatus::kSmuRefused);
    CHECK_EQ(rig.bar.peek(kRlcPgCntl), 0x11);
    CHECK(power.set_gating(false) == PowerGatingStatus::kSmuRefused);
    CHECK_EQ(rig.bar.peek(kRlcPgCntl), 0x11);
  }
  // Safe mode never entered; a dead device.
  {
    Rig rig(Chip::kRembrandt);
    safe_mode_model(rig, false);
    Gfxoff smu(rig.bar);
    AmdNavi2xGfxPower power(rig.gfx, smu);
    CHECK(power.set_gating(true) == PowerGatingStatus::kSafeModeTimeout);
    CHECK(rig.bar.writes_to(kRlcPgCntl).empty());
    CHECK(smu.votes.empty());
    CHECK_EQ(rig.bar.writes_to(kRlcSafeMode).back(), 1);   // safe mode left again
    Rig dead(Chip::kRembrandt);
    dead.bar.set_dead(true);
    Gfxoff smu2(dead.bar);
    AmdNavi2xGfxPower p2(dead.gfx, smu2);
    CHECK(p2.set_gating(true) == PowerGatingStatus::kDeviceLost);
  }
  // Navi 21: the vote alone; a VF: nothing.
  {
    Rig rig(Chip::kNavi21);
    Gfxoff smu(rig.bar);
    AmdNavi2xGfxPower power(rig.gfx, smu);
    CHECK(!power.rlc_power_gating());
    rig.bar.clear_log();
    CHECK(power.set_gating(true) == PowerGatingStatus::kOk);
    CHECK(rig.bar.writes().empty());
    CHECK(smu.votes.size() == 1 && smu.votes[0].allow);
    AmdNavi2xGfxPower vf(rig.gfx, smu, true);
    CHECK(vf.set_gating(true) == PowerGatingStatus::kNotSupported);
    CHECK(!vf.rlc_power_gating());
  }
  // Several threads gate and un-gate at once: every request is whole (safe mode entered and left in pairs, the vote order kept per
  // request), and the last state is the register state.
  {
    Rig rig(Chip::kVanGogh);
    safe_mode_model(rig);
    Gfxoff smu(rig.bar);
    AmdNavi2xGfxPower power(rig.gfx, smu);
    std::atomic<uint32_t> failures{0};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        for (uint32_t i = 0; i < 200; ++i) {
          if (power.set_gating(((i + t) & 1) == 0) != PowerGatingStatus::kOk) failures.fetch_add(1);
        }
      });
    }
    for (std::thread& th : threads) th.join();
    CHECK_EQ(failures.load(), 0);
    CHECK_EQ(smu.votes.size(), 800);
    for (const Gfxoff::Vote& v : smu.votes) CHECK(!v.allow || v.pg_enable == 1);   // GFXOFF allowed only while the RLC gating is armed
    const std::vector<uint64_t> modes = rig.bar.writes_to(kRlcSafeMode);
    CHECK_EQ(modes.size(), 1600);
    for (size_t i = 0; i + 1 < modes.size(); i += 2) CHECK(modes[i] == 3 && modes[i + 1] == 1);
    CHECK_EQ(rig.bar.peek(kRlcPgCntl) & 1, power.gated() ? 1 : 0);
  }
  // The Van Gogh shutdown hook of the command processor.
  {
    Rig rig(Chip::kVanGogh, 1);
    safe_mode_model(rig);
    Gfxoff smu(rig.bar);
    AmdNavi2xGfxPower power(rig.gfx, smu);
    CHECK(rig.cp->start(rig.config) == CpStatus::kOk);
    CHECK(power.set_gating(true) == PowerGatingStatus::kOk);
    rig.bar.clear_log();
    CHECK(rig.cp->stop(&power) == CpStatus::kOk);
    CHECK_EQ(rig.bar.peek(kRlcPgCntl) & 1, 0);
    CHECK(index_of_offset(rig.bar, kRlcPgCntl) < index_of_write(rig.bar, kCpMecCntl, 0x50000000u));
  }
  CHECK(strcmp(power_gating_status_name(PowerGatingStatus::kSmuRefused), "SMU refused") == 0);
}

}  // namespace

int main() {
  test_layout();
  test_compute_mqd();
  test_gfx_mqd();
  test_commit_kiq();
  test_legacy_ring();
  test_start_mqd();
  test_start_legacy();
  test_start_refusals();
  test_start_failures();
  test_ib_test();
  test_preempt();
  test_stop();
  test_hdp_flush();
  test_vm_flush();
  test_kiq_flush();
  test_vf_access();
  test_power_gating();
  if (g_failed != 0) {
    printf("AmdNavi2xCpTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xCpTest: all passed\n");
  return 0;
}
