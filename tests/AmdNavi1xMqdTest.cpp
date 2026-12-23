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

// Host test of the Navi 1x MQDs, the KIQ commit and the queue resets (Navi1x.md 10.2, 10.3, 10.7) against the unit's register model: every
// field of the compute and graphics MQDs worked out by hand from the document's table (normal, high-priority, KIQ and doorbell-less
// queues; the two reset-default fields), every bad setup refused with the buffer untouched, the exact register order of the KIQ commit
// (idle queue, active queue dequeued first, a dequeue that never finishes, a virtual function, no doorbells, bad arguments), and the
// compute and graphics queue resets with their time-outs.
#include <stdio.h>
#include <set>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMqd.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;
namespace g = reg::gc;
namespace cm = layout::compute_mqd;
namespace gm = layout::gfx_mqd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ComputeQueueSetup compute_setup() {
  ComputeQueueSetup s;
  s.mqd_address = 0x0000001234567000ull;
  s.eop_address = 0x0000012345001000ull;
  s.ring_address = 0x0000014500100000ull;
  s.ring_bytes = 4096;
  s.rptr_address = 0x0000004580000020ull;
  s.wptr_address = 0x0000004580000028ull;
  s.use_doorbell = true;
  s.doorbell_slot = 6;
  return s;
}
constexpr ComputeDefaults kDefaults{0x0BE05501u, 0x00100007u};

// The words the test expects to be non-zero, and their values; every other word must be 0.
bool only(const std::vector<uint32_t>& mqd, const std::vector<std::pair<uint32_t, uint32_t>>& expected) {
  std::set<uint32_t> seen;
  bool ok = true;
  for (const auto& [index, value] : expected) {
    seen.insert(index);
    if (mqd[index] != value) {
      printf("  word %u: 0x%08x, expected 0x%08x\n", index, mqd[index], value);
      ok = false;
    }
  }
  for (uint32_t i = 0; i < mqd.size(); ++i) {
    if (seen.count(i) == 0 && mqd[i] != 0) {
      printf("  word %u: 0x%08x, expected 0\n", i, mqd[i]);
      ok = false;
    }
  }
  return ok;
}

std::vector<std::pair<uint32_t, uint32_t>> compute_expected() {
  return {
      {cm::kHeader, 0xC0310800u},
      {cm::kComputePipelinestatEnable, 1},
      {cm::kComputeStaticThreadMgmtSe0, 0xFFFFFFFFu},
      {cm::kComputeStaticThreadMgmtSe1, 0xFFFFFFFFu},
      {cm::kComputeStaticThreadMgmtSe2, 0xFFFFFFFFu},
      {cm::kComputeStaticThreadMgmtSe3, 0xFFFFFFFFu},
      {cm::kComputeMiscReserved, 3},
      {cm::kCpHqdEopBaseAddrLo, 0x23450010u},   // 0x12345001000 >> 8
      {cm::kCpHqdEopBaseAddrHi, 0x1},           // >> 40
      {cm::kCpHqdEopControl, 8},                // EOP_SIZE log2(2048 / 4) - 1
      {cm::kCpHqdPqDoorbellControl, 0x40000018u},   // DOORBELL_OFFSET 6 [27:2], DOORBELL_EN [30]
      {cm::kCpMqdBaseAddrLo, 0x34567000u},
      {cm::kCpMqdBaseAddrHi, 0x12},
      {cm::kCpHqdPqBaseLo, 0x45001000u},
      {cm::kCpHqdPqBaseHi, 0x1},
      {cm::kCpHqdPqControl, 0xD0000909u},       // QUEUE_SIZE 9, RPTR_BLOCK_SIZE 9, UNORD_DISPATCH, PRIV_STATE, KMD_QUEUE
      {cm::kCpHqdPqRptrReportAddrLo, 0x80000020u},
      {cm::kCpHqdPqRptrReportAddrHi, 0x45},
      {cm::kCpHqdPqWptrPollAddrLo, 0x80000028u},
      {cm::kCpHqdPqWptrPollAddrHi, 0x45},
      {cm::kCpHqdPersistentState, 0x0BE05301u},   // PRELOAD_SIZE [17:8] = 0x53, the rest as the reset default
      {cm::kCpHqdIbControl, 0x00300007u},         // MIN_IB_AVAIL_SIZE [21:20] = 3
      {cm::kCpHqdQuantum, 0x111u},                // QUANTUM_EN, QUANTUM_SCALE [4], QUANTUM_DURATION 1 [13:8]
  };
}

void test_compute_mqd() {
  std::vector<uint32_t> mqd(512, 0xA5A5A5A5u);
  CHECK(init_compute_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), compute_setup(), kDefaults));
  CHECK(only(mqd, compute_expected()));
  // High priority: TUNNEL_DISPATCH, pipe priority 2, queue priority 15.
  ComputeQueueSetup high = compute_setup();
  high.high_priority = true;
  CHECK(init_compute_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), high, kDefaults));
  std::vector<std::pair<uint32_t, uint32_t>> e = compute_expected();
  for (auto& [index, value] : e)
    if (index == cm::kCpHqdPqControl) value |= 1u << 29;
  e.push_back({cm::kCpHqdPipePriority, 2});
  e.push_back({cm::kCpHqdQueuePriority, 15});
  CHECK(only(mqd, e));
  // The KIQ (active, committed by registers) without a doorbell.
  ComputeQueueSetup kiq = compute_setup();
  kiq.kiq = true;
  kiq.use_doorbell = false;
  CHECK(init_compute_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), kiq, kDefaults));
  e = compute_expected();
  for (auto& [index, value] : e)
    if (index == cm::kCpHqdPqDoorbellControl) value = 0;
  e.push_back({cm::kCpHqdActive, 1});
  CHECK(only(mqd, e));
  // A bigger view: only the 512 dwords of the structure are written.
  std::vector<uint32_t> page(1024, 0x77777777u);
  CHECK(init_compute_mqd(ArrayView<uint32_t>(page.data(), page.size()), compute_setup(), kDefaults));
  CHECK(page[511] == 0 && page[512] == 0x77777777u && page[1023] == 0x77777777u);
}

void test_compute_mqd_refused() {
  const ComputeQueueSetup good = compute_setup();
  std::vector<ComputeQueueSetup> bad(11, good);
  bad[0].mqd_address += 0x800;               // not 4 KiB aligned
  bad[1].eop_address += 0x80;                // not 256-byte aligned
  bad[2].ring_address += 0x40;
  bad[3].ring_bytes = 512;                   // below 1 KiB
  bad[4].ring_bytes = 3000;                  // not a power of two
  bad[5].rptr_address += 2;
  bad[6].wptr_address += 4;                  // 4- but not 8-byte aligned
  bad[7].doorbell_slot = 1u << 26;           // does not fit DOORBELL_OFFSET
  bad[8].ring_address = (1ull << 44) - 0x800;   // the ring runs past 44 bits
  bad[9].eop_address = 1ull << 44;
  bad[10].ring_bytes = 0;
  for (const ComputeQueueSetup& s : bad) {
    std::vector<uint32_t> mqd(512, 0x5A5A5A5Au);
    CHECK(!init_compute_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), s, kDefaults));
    CHECK(mqd == std::vector<uint32_t>(512, 0x5A5A5A5Au));
  }
  std::vector<uint32_t> short_view(511, 0x5A5A5A5Au);
  CHECK(!init_compute_mqd(ArrayView<uint32_t>(short_view.data(), short_view.size()), good, kDefaults));
  CHECK(short_view == std::vector<uint32_t>(511, 0x5A5A5A5Au));
  ComputeQueueSetup no_doorbell = good;
  no_doorbell.use_doorbell = false;
  no_doorbell.doorbell_slot = 1u << 26;   // ignored without a doorbell
  std::vector<uint32_t> mqd(512, 0);
  CHECK(init_compute_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), no_doorbell, kDefaults));
}

void test_gfx_mqd() {
  GfxQueueSetup s;
  s.mqd_address = 0x0000001234567000ull;
  s.ring_address = 0x0000014500200000ull;
  s.ring_bytes = 8192;
  s.rptr_address = 0x0000004580000040ull;
  s.wptr_address = 0x0000004580000048ull;
  s.use_doorbell = true;
  s.doorbell_slot = 0x116;   // graphics ring 0: 64-bit doorbell 0x08B
  std::vector<uint32_t> mqd(512, 0xA5A5A5A5u);
  CHECK(init_gfx_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), s));
  CHECK(only(mqd, {
                      {gm::kCpMqdBaseAddr, 0x34567000u},
                      {gm::kCpMqdBaseAddrHi, 0x12},
                      {gm::kCpGfxMqdControl, 0x100},        // PRIV_STATE [8]
                      {gm::kCpGfxHqdQuantum, 1},            // QUANTUM_EN
                      {gm::kCpGfxHqdBase, 0x45002000u},
                      {gm::kCpGfxHqdBaseHi, 0x1},
                      {gm::kCpGfxHqdRptrAddr, 0x80000040u},
                      {gm::kCpGfxHqdRptrAddrHi, 0x45},
                      {gm::kCpRbWptrPollAddrLo, 0x80000048u},
                      {gm::kCpRbWptrPollAddrHi, 0x45},
                      {gm::kCpGfxHqdCntl, 0x80Au},          // RB_BUFSZ log2(2048) - 1 = 10, RB_BLKSZ 8
                      {gm::kCpRbDoorbellControl, 0x40000458u},
                      {gm::kCpGfxHqdActive, 1},
                  }));
  GfxQueueSetup bad = s;
  bad.ring_bytes = 1000;
  std::vector<uint32_t> untouched(512, 0x5A5A5A5Au);
  CHECK(!init_gfx_mqd(ArrayView<uint32_t>(untouched.data(), untouched.size()), bad));
  bad = s;
  bad.wptr_address += 2;
  CHECK(!init_gfx_mqd(ArrayView<uint32_t>(untouched.data(), untouched.size()), bad));
  bad = s;
  bad.mqd_address += 0x100;
  CHECK(!init_gfx_mqd(ArrayView<uint32_t>(untouched.data(), untouched.size()), bad));
  CHECK(untouched == std::vector<uint32_t>(512, 0x5A5A5A5Au));
  // 10.9: CP_GFX_HQD_QUEUE_PRIORITY (dword 134) is 1 for a queue of the maximum priority, else 0 (above).
  CHECK(mqd[gm::kCpGfxHqdQueuePriority] == 0 && gm::kCpGfxHqdQueuePriority == 134);
  s.maximum_priority = true;
  CHECK(init_gfx_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), s) && mqd[gm::kCpGfxHqdQueuePriority] == 1);
  s.maximum_priority = false;
  s.use_doorbell = false;
  CHECK(init_gfx_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), s) && mqd[gm::kCpRbDoorbellControl] == 0);
}

using W = drivertest::RegisterModel::Write;

std::vector<uint32_t> kiq_mqd(bool doorbell) {
  ComputeQueueSetup s = compute_setup();
  s.kiq = true;
  s.use_doorbell = doorbell;
  s.doorbell_slot = 0;   // the KIQ's 64-bit doorbell 0
  std::vector<uint32_t> mqd(512, 0);
  CHECK(init_compute_mqd(ArrayView<uint32_t>(mqd.data(), mqd.size()), s, kDefaults));
  return mqd;
}

std::vector<W> commit_tail(const std::vector<uint32_t>& m, bool doorbell) {
  std::vector<W> w = {
      {g::kCpHqdPqDoorbellControl, 0},
      {g::kCpHqdEopBaseAddr, m[cm::kCpHqdEopBaseAddrLo]},
      {g::kCpHqdEopBaseAddrHi, m[cm::kCpHqdEopBaseAddrHi]},
      {g::kCpHqdEopControl, m[cm::kCpHqdEopControl]},
      {g::kCpMqdBaseAddr, m[cm::kCpMqdBaseAddrLo]},
      {g::kCpMqdBaseAddrHi, m[cm::kCpMqdBaseAddrHi]},
      {g::kCpMqdControl, m[cm::kCpMqdControl]},
      {g::kCpHqdPqBase, m[cm::kCpHqdPqBaseLo]},
      {g::kCpHqdPqBaseHi, m[cm::kCpHqdPqBaseHi]},
      {g::kCpHqdPqControl, m[cm::kCpHqdPqControl]},
      {g::kCpHqdPqRptrReportAddr, m[cm::kCpHqdPqRptrReportAddrLo]},
      {g::kCpHqdPqRptrReportAddrHi, m[cm::kCpHqdPqRptrReportAddrHi]},
      {g::kCpHqdPqWptrPollAddr, m[cm::kCpHqdPqWptrPollAddrLo]},
      {g::kCpHqdPqWptrPollAddrHi, m[cm::kCpHqdPqWptrPollAddrHi]},
  };
  if (doorbell) {
    w.push_back({g::kCpMecDoorbellRangeLower, 0});           // (KIQ doorbell 0 * 2) << 2
    w.push_back({g::kCpMecDoorbellRangeUpper, 0x450});       // (0x08A * 2) << 2
  }
  w.push_back({g::kCpHqdPqDoorbellControl, m[cm::kCpHqdPqDoorbellControl]});
  w.push_back({g::kCpHqdPqWptrLo, 0});
  w.push_back({g::kCpHqdPqWptrHi, 0});
  w.push_back({g::kCpHqdVmid, 0});
  w.push_back({g::kCpHqdPersistentState, m[cm::kCpHqdPersistentState]});
  w.push_back({g::kCpHqdActive, 1});
  if (doorbell) w.push_back({kCpPqStatus, 0x3});   // DOORBELL_ENABLE set, bit 0 kept
  w.push_back({g::kGrbmGfxCntl, 0});
  return w;
}

void test_commit_kiq() {
  const std::vector<uint32_t> m = kiq_mqd(true);
  CHECK(m[cm::kCpHqdPqDoorbellControl] == 0x40000000u);
  {
    FakeAmdNavi1xDevice d;
    d.bar.poke(kCpPqWptrPollCntl, 0x80000010u);
    d.bar.poke(kCpPqStatus, 0x1);
    CHECK(commit_kiq(d.gc, ArrayView<const uint32_t>(m.data(), m.size()), 1, 3, 0, true, 0, false) == QueueStatus::kOk);
    std::vector<W> want = {{g::kGrbmGfxCntl, 0x7},              // PIPE 3 | ME 1 << 2
                           {kCpPqWptrPollCntl, 0x00000010u}};   // EN cleared, PERIOD kept
    for (const W& w : commit_tail(m, true)) want.push_back(w);
    CHECK(d.bar.wrote_exactly(want));
    CHECK(d.bar.read_count(g::kCpHqdActive) == 1);
  }
  {
    // Still active: dequeued first (DEQUEUE_REQUEST 1, wait, then the MQD's zeros).
    FakeAmdNavi1xDevice d;
    d.bar.poke(g::kCpHqdActive, 1);
    d.bar.define(g::kCpHqdDequeueRequest).on_write([&d](uint64_t v) {
      if (v == 1) d.time.at(30, [&d] { d.bar.poke(g::kCpHqdActive, 0); });
    });
    CHECK(commit_kiq(d.gc, ArrayView<const uint32_t>(m.data(), m.size()), 1, 3, 0, true, 0, false) == QueueStatus::kOk);
    std::vector<W> want = {{g::kGrbmGfxCntl, 0x7}, {kCpPqWptrPollCntl, 0}, {g::kCpHqdDequeueRequest, 1}, {g::kCpHqdDequeueRequest, 0},
                           {g::kCpHqdPqRptr, 0},   {g::kCpHqdPqWptrLo, 0}, {g::kCpHqdPqWptrHi, 0}};
    for (const W& w : commit_tail(m, true)) want.push_back(w);
    want[want.size() - 2] = {kCpPqStatus, 0x2};
    CHECK(d.bar.wrote_exactly(want));
    CHECK(d.time.total_delay_us() >= 30 && d.time.total_delay_us() < 100);
  }
  {
    // The dequeue never finishes: 100 ms, then deselect and kTimeout with nothing of the MQD written.
    FakeAmdNavi1xDevice d;
    d.bar.poke(g::kCpHqdActive, 1);
    CHECK(commit_kiq(d.gc, ArrayView<const uint32_t>(m.data(), m.size()), 1, 3, 0, true, 0, false) == QueueStatus::kTimeout);
    CHECK(d.time.total_delay_us() >= kQueueTimeoutUs);
    CHECK(d.bar.writes_to(g::kGrbmGfxCntl) == std::vector<uint64_t>({0x7, 0}) && d.bar.writes_to(g::kCpHqdEopBaseAddr).empty());
  }
  {
    // A virtual function writes CP_HQD_ACTIVE = 0 first; without doorbells there is no MEC range and no CP_PQ_STATUS.
    const std::vector<uint32_t> plain = kiq_mqd(false);
    FakeAmdNavi1xDevice d;
    CHECK(commit_kiq(d.gc, ArrayView<const uint32_t>(plain.data(), plain.size()), 2, 1, 4, false, 0, true) == QueueStatus::kOk);
    std::vector<W> want = {{g::kGrbmGfxCntl, 0x409}, {g::kCpHqdActive, 0}, {kCpPqWptrPollCntl, 0}};   // PIPE 1 | ME 2 << 2 | QUEUE 4 << 8
    for (const W& w : commit_tail(plain, false)) want.push_back(w);
    CHECK(d.bar.wrote_exactly(want));
  }
  {
    FakeAmdNavi1xDevice d;
    const ArrayView<const uint32_t> view(m.data(), m.size());
    CHECK(commit_kiq(d.gc, view, 0, 0, 0, true, 0, false) == QueueStatus::kBadArgument);
    CHECK(commit_kiq(d.gc, view, 3, 0, 0, true, 0, false) == QueueStatus::kBadArgument);
    CHECK(commit_kiq(d.gc, view, 1, 4, 0, true, 0, false) == QueueStatus::kBadArgument);
    CHECK(commit_kiq(d.gc, view, 1, 0, 8, true, 0, false) == QueueStatus::kBadArgument);
    CHECK(commit_kiq(d.gc, view, 1, 0, 0, true, 0x8B, false) == QueueStatus::kBadArgument);
    CHECK(commit_kiq(d.gc, view.first(511), 1, 0, 0, true, 0, false) == QueueStatus::kBadArgument);
    CHECK(d.bar.write_count() == 0);
  }
}

void test_defaults_and_resets() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(g::kCpHqdPersistentState, 0x0BE05501u);
  d.bar.poke(g::kCpHqdIbControl, 0x00100007u);
  const ComputeDefaults read = read_compute_defaults(d.gc, 1, 2, 5);
  CHECK(read.persistent_state == 0x0BE05501u && read.ib_control == 0x00100007u);
  CHECK(d.bar.wrote_exactly({{g::kGrbmGfxCntl, 0x506}, {g::kGrbmGfxCntl, 0}}));
  {
    FakeAmdNavi1xDevice r;
    r.bar.poke(g::kCpHqdActive, 1);
    r.bar.define(g::kSpiComputeQueueReset).on_write([&r](uint64_t) { r.time.at(10, [&r] { r.bar.poke(g::kCpHqdActive, 0); }); });
    CHECK(reset_compute_queue(r.gc, 1, 0, 2) == QueueStatus::kOk);
    CHECK(r.bar.wrote_exactly({{g::kGrbmGfxCntl, 0x204}, {g::kCpHqdDequeueRequest, 2}, {g::kSpiComputeQueueReset, 1}, {g::kGrbmGfxCntl, 0}}));
    FakeAmdNavi1xDevice stuck;
    stuck.bar.poke(g::kCpHqdActive, 1);
    CHECK(reset_compute_queue(stuck.gc, 1, 0, 2) == QueueStatus::kTimeout && stuck.time.total_delay_us() >= kQueueTimeoutUs);
    CHECK(stuck.bar.writes_to(g::kGrbmGfxCntl).back() == 0);
    CHECK(reset_compute_queue(stuck.gc, 0, 0, 0) == QueueStatus::kBadArgument);
  }
  {
    FakeAmdNavi1xDevice r;
    CHECK(reset_gfx_queue(r.gc, 1, 3, 5) == QueueStatus::kOk);
    CHECK(r.bar.wrote_exactly({{g::kGrbmGfxIndex, 0x80000000u},
                               {g::kCpVmidReset, 0x08000020u},   // RESET_REQUEST 1 << 5, PIPE1_QUEUES 1 << 3
                               {g::kGrbmGfxIndex, 0xE0000000u},
                               {g::kGrbmGfxCntl, 0x301},
                               {g::kGrbmGfxCntl, 0}}));
    FakeAmdNavi1xDevice p0;
    CHECK(reset_gfx_queue(p0.gc, 0, 7, 15) == QueueStatus::kOk && p0.bar.peek(g::kCpVmidReset) == (0x8000u | 0x80u << 16));
    FakeAmdNavi1xDevice stuck;
    stuck.bar.poke(g::kCpGfxHqdActive, 1);
    CHECK(reset_gfx_queue(stuck.gc, 0, 0, 1) == QueueStatus::kTimeout && stuck.time.total_delay_us() >= kQueueTimeoutUs);
    const uint64_t count = stuck.bar.write_count();
    CHECK(reset_gfx_queue(stuck.gc, 2, 0, 0) == QueueStatus::kBadArgument);
    CHECK(reset_gfx_queue(stuck.gc, 0, 8, 0) == QueueStatus::kBadArgument);
    CHECK(reset_gfx_queue(stuck.gc, 0, 0, 16) == QueueStatus::kBadArgument);
    CHECK(stuck.bar.write_count() == count);
  }
}

}  // namespace

int main() {
  test_compute_mqd();
  test_compute_mqd_refused();
  test_gfx_mqd();
  test_commit_kiq();
  test_defaults_and_resets();
  if (g_failed != 0) {
    printf("AmdNavi1xMqdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xMqdTest: all passed\n");
  return 0;
}
