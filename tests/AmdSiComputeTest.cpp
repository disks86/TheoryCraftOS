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

// Host test of the GFX7 compute queues (docs/Hardware/AMD/SouthernSeaIslands.md 6.5, 7.9, 10.2, 7.11 and the MQD of the Structures
// companion) against FakeAmdSiGpu, FakeAmdSiVram and DmaArena memory. The MEC side is a model written here from the document:
//   - the registers 0xC904 to 0xC99C are banked by the SRBM_GFX_CNTL value (MEID, pipe, queue), as 6.3 / 7.9 select them;
//   - CP_HQD_DEQUEUE_REQUEST = 1 deactivates the selected queue (or never, for the time-out case);
//   - a doorbell write runs the active queue whose doorbell control has DOORBELL_EN and that slot, while CP_MEC_CNTL is un-halted: it
//     checks the doorbell value against the write-pointer shadow at CP_HQD_PQ_WPTR_POLL_ADDR, runs the ring at CP_HQD_PQ_BASE (size from
//     QUEUE_SIZE) through the GART, executes SET_UCONFIG_REG and skips the filler, and reports its read pointer at
//     CP_HQD_PQ_RPTR_REPORT_ADDR.
// The MQD the driver leaves in memory is compared word by word with values worked out from 7.9 and with the registers it wrote; the write
// order (words 54-85, then 51-53) is checked; failures: bad queues, GFX6, every allocation, a full ring, a dequeue that times out, bad
// doorbells; several threads submit to one queue.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCompute.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0;
constexpr uint64_t kGartStart = 0x100000000ull;
constexpr uint32_t kSrbmGfxCntl = 0xE44;
constexpr uint32_t kCpMecCntl = 0x8234;
constexpr uint32_t kCpCpfDebug = 0xC200;
constexpr uint32_t kCpPqWptrPollCntl = 0xC20C;
constexpr uint32_t kBankFirst = 0xC904;
constexpr uint32_t kBankLast = 0xC99C;
constexpr uint32_t kScratch0 = 0x30100;

// Register offsets from 7.9.
constexpr uint32_t kEopBase = 0xC904, kEopBaseHi = 0xC908, kEopVmid = 0xC90C, kEopControl = 0xC910;
constexpr uint32_t kMqdBase = 0xC914, kMqdBaseHi = 0xC918, kActive = 0xC91C, kVmid = 0xC920, kQuantum = 0xC930;
constexpr uint32_t kPqBase = 0xC934, kPqBaseHi = 0xC938, kPqRptr = 0xC93C, kRptrReport = 0xC940, kRptrReportHi = 0xC944;
constexpr uint32_t kWptrPoll = 0xC948, kWptrPollHi = 0xC94C, kDoorbellControl = 0xC950, kPqWptr = 0xC954, kPqControl = 0xC958;
constexpr uint32_t kIbControl = 0xC968, kDequeue = 0xC974, kMqdControl = 0xC99C;

uint32_t srbm(uint32_t me, uint32_t pipe, uint32_t queue) { return pipe | me << 2 | queue << 8; }

struct Rig {
  Rig(Gen gen, Chip chip) : gpu(gen), access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), vm(access, chip),
                            window(kVramMc, 4 << 20), vram(window, kVramMc, 1ull << 30), gart(vram, vm), doorbells("doorbell", 0x2000),
                            chip(chip) {
    if (!vram.reset(0x10000) || !gart.create(kGartStart, 64 << 20)) abort();
    gpu.bar.poke(0x153C, gart.table() >> 12);
    gpu.bar.poke(0x155C, kGartStart >> 12);
    gpu.bar.poke(kCpMecCntl, 0x50000000);   // both MECs halted after the microcode load
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
  AmdSiGart gart;
  drivertest::RegisterModel doorbells;
  Chip chip;
  drivertest::DmaArena arena;
};

struct MecModel {
  explicit MecModel(Rig& r) : rig(r) {
    for (uint32_t off = kBankFirst; off <= kBankLast; off += 4) {
      rig.gpu.bar.define(off)
          .on_read([this, off](uint64_t) {
            std::lock_guard<std::mutex> g(mutex);
            return uint64_t{bank[selected()][off]};
          })
          .on_write([this, off](uint64_t v) { written(off, static_cast<uint32_t>(v)); });
    }
    for (uint32_t slot = 0; slot < 0x40; ++slot) {
      rig.doorbells.define(slot * 4).on_write([this, slot](uint64_t v) { doorbell(slot, static_cast<uint32_t>(v)); });
    }
  }
  uint32_t selected() const { return static_cast<uint32_t>(rig.gpu.bar.peek(kSrbmGfxCntl)) & 0x7FF; }
  void written(uint32_t off, uint32_t v) {
    std::lock_guard<std::mutex> g(mutex);
    const uint32_t key = selected();
    bank[key][off] = v;
    order.push_back({key, off, v});
    if (off == kDequeue && (v & 1) != 0 && !dequeue_never) bank[key][kActive] = 0;
  }
  uint32_t get(uint32_t key, uint32_t off) {
    std::lock_guard<std::mutex> g(mutex);
    return bank[key][off];
  }
  void set(uint32_t key, uint32_t off, uint32_t v) {
    std::lock_guard<std::mutex> g(mutex);
    bank[key][off] = v;
  }
  uint8_t* translate(uint64_t gpu) {
    const uint64_t table = rig.gpu.bar.peek(0x153C) << 12;
    const uint64_t start = rig.gpu.bar.peek(0x155C) << 12;
    if (gpu < start) return nullptr;
    const uint64_t entry = rig.window.peek64(table + ((gpu - start) >> 12) * 8);
    if ((entry & 1) == 0) return nullptr;
    return hardware::driver::dma_pointer((entry & 0xFFFFFFF000ull) | (gpu & 0xFFF));
  }
  bool load(uint64_t gpu, uint32_t* out) {
    uint8_t* p = translate(gpu);
    if (!p) return false;
    memcpy(out, p, 4);
    return true;
  }
  void store(uint64_t gpu, uint32_t v) {
    uint8_t* p = translate(gpu);
    if (p) memcpy(p, &v, 4); else ++faults;
  }
  void doorbell(uint32_t slot, uint32_t value) {
    std::lock_guard<std::mutex> g(mutex);
    ++doorbell_writes;
    if (stalled || rig.gpu.bar.peek(kCpMecCntl) != 0) return;
    for (auto& [key, regs] : bank) {
      const uint32_t bell = regs[kDoorbellControl];
      if ((regs[kActive] & 1) == 0 || (bell & (1u << 30)) == 0 || ((bell >> 2) & 0x1FFFFF) != slot) continue;
      uint32_t shadow = 0;
      const uint64_t poll = regs[kWptrPoll] | uint64_t{regs[kWptrPollHi]} << 32;
      if (!load(poll, &shadow) || shadow != value) ++shadow_mismatch;
      const uint32_t words = (8u << (regs[kPqControl] & 0x3F)) / 4;
      const uint64_t base = (uint64_t{regs[kPqBase]} | uint64_t{regs[kPqBaseHi]} << 32) << 8;
      uint32_t& rptr = rptrs[key];
      std::vector<uint32_t> stream;
      for (uint32_t at = rptr; at != (value & (words - 1)); at = (at + 1) & (words - 1)) {
        uint32_t w = 0;
        if (!load(base + 4ull * at, &w)) { ++faults; break; }
        stream.push_back(w);
      }
      execute(stream);
      rptr = value & (words - 1);
      store(regs[kRptrReport] | uint64_t{regs[kRptrReportHi]} << 32, rptr);
      ++runs;
    }
  }
  void execute(const std::vector<uint32_t>& s) {
    size_t k = 0;
    while (k < s.size()) {
      const uint32_t h = s[k];
      if (h == 0xFFFF1000u) { ++fillers; ++k; continue; }
      if ((h >> 30) != 3) { ++bad_packets; return; }
      const uint32_t count = ((h >> 16) & 0x3FFF) + 1;
      const uint32_t op = (h >> 8) & 0xFF;
      if (k + count >= s.size()) { ++bad_packets; return; }
      if (op == 0x79 && count == 2) {   // SET_UCONFIG_REG
        rig.gpu.bar.poke(0x30000 + s[k + 1] * 4, s[k + 2]);
        ++uconfig_writes;
      }
      k += 1 + count;
    }
  }

  struct Written { uint32_t key, offset, value; };
  Rig& rig;
  std::mutex mutex;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> bank;
  std::map<uint32_t, uint32_t> rptrs;
  std::vector<Written> order;
  bool dequeue_never = false;
  bool stalled = false;
  int faults = 0, shadow_mismatch = 0, bad_packets = 0, fillers = 0, runs = 0, doorbell_writes = 0;
  std::atomic<int> uconfig_writes{0};
};

ArrayView<const uint32_t> view(const std::vector<uint32_t>& v) { return ArrayView<const uint32_t>(v.data(), v.size()); }

void test_queue_ids() {
  CHECK(compute_queue_valid(Chip::Bonaire, ComputeQueueId{1, 0, 0}));
  CHECK(compute_queue_valid(Chip::Bonaire, ComputeQueueId{1, 3, 7}));
  CHECK(!compute_queue_valid(Chip::Bonaire, ComputeQueueId{2, 0, 0}));
  CHECK(compute_queue_valid(Chip::Kaveri, ComputeQueueId{2, 3, 7}));
  CHECK(!compute_queue_valid(Chip::Kaveri, ComputeQueueId{3, 0, 0}));
  CHECK(!compute_queue_valid(Chip::Hawaii, ComputeQueueId{0, 0, 0}));
  CHECK(!compute_queue_valid(Chip::Hawaii, ComputeQueueId{1, 4, 0}));
  CHECK(!compute_queue_valid(Chip::Hawaii, ComputeQueueId{1, 0, 8}));
  CHECK(!compute_queue_valid(Chip::Tahiti, ComputeQueueId{1, 0, 0}));
  CHECK(!compute_queue_valid(Chip::Count, ComputeQueueId{1, 0, 0}));
}

void test_mec_start() {
  Rig rig(Gen::Gfx7, Chip::Bonaire);
  MecModel model(rig);
  rig.gpu.bar.poke(kCpCpfDebug, 0x10);
  model.set(srbm(1, 1, 0), kEopControl, 0x1000 | 0x3F);   // other bits kept, the size replaced
  AmdSiMec mec(rig.access, rig.chip);
  CHECK(mec.start(rig.arena, rig.gart, 0x3));
  CHECK(mec.started());
  CHECK_EQ(rig.gpu.bar.peek(kCpMecCntl), 0);
  CHECK_EQ(rig.gpu.bar.peek(kCpCpfDebug), 0x10 | 1u << 23);
  CHECK_EQ(rig.gpu.bar.peek(kSrbmGfxCntl), 0);
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    const uint64_t eop = mec.eop_gpu(1, pipe);
    CHECK(eop != 0 && (eop & 0xFF) == 0);
    CHECK_EQ(model.get(srbm(1, pipe, 0), kEopBase), static_cast<uint32_t>(eop >> 8));
    CHECK_EQ(model.get(srbm(1, pipe, 0), kEopBaseHi), static_cast<uint32_t>((eop >> 8) >> 32));
    CHECK_EQ(model.get(srbm(1, pipe, 0), kEopVmid), 0);
    const ByteView m = mec.eop_memory(1, pipe);
    CHECK_EQ(m.size(), kEopBytesPerPipe);
    bool zero = true;
    for (uint64_t i = 0; i < m.size(); ++i) zero = zero && m[i] == 0;
    CHECK(zero);
    CHECK(model.translate(eop) == m.data());
  }
  CHECK_EQ(model.get(srbm(1, 0, 0), kEopControl), 8);
  CHECK_EQ(model.get(srbm(1, 1, 0), kEopControl), 0x1000 | 8);
  CHECK_EQ(mec.eop_gpu(1, 2), 0);
  CHECK_EQ(mec.eop_gpu(3, 0), 0);
  CHECK_EQ(rig.arena.live_device_allocations(), 2);
  mec.stop();
  CHECK(!mec.started());
  CHECK_EQ(rig.gpu.bar.peek(kCpMecCntl), 0x50000000);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);

  // Refusals: an empty mask, MEC 2 on a one-MEC chip, GFX6.
  CHECK(!mec.start(rig.arena, rig.gart, 0));
  CHECK(!mec.start(rig.arena, rig.gart, 1u << 4));
  // Every allocation failing: nothing kept, the MEC halted.
  for (uint32_t n = 0; n < 4; ++n) {
    rig.arena.fail_after(n, true);
    CHECK(!mec.start(rig.arena, rig.gart, 0xF));
    rig.arena.clear_failures();
    CHECK(!mec.started());
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    CHECK_EQ(rig.gpu.bar.peek(kCpMecCntl), 0x50000000);
  }
  CHECK(mec.start(rig.arena, rig.gart, 0xF));

  Rig kaveri(Gen::Gfx7, Chip::Kaveri);
  MecModel kmodel(kaveri);
  AmdSiMec kmec(kaveri.access, kaveri.chip);
  CHECK(kmec.start(kaveri.arena, kaveri.gart, 1u << 5));
  CHECK_EQ(kmodel.get(srbm(2, 1, 0), kEopControl), 8);
  CHECK_EQ(kmodel.get(srbm(2, 1, 0), kEopBase), static_cast<uint32_t>(kmec.eop_gpu(2, 1) >> 8));
  CHECK(!kmec.start(kaveri.arena, kaveri.gart, 1u << 8));

  Rig tahiti(Gen::Gfx6, Chip::Tahiti);
  AmdSiMec t(tahiti.access, tahiti.chip);
  CHECK(!t.start(tahiti.arena, tahiti.gart, 1));
  AmdSiComputeQueue tq(tahiti.access, tahiti.chip, ComputeQueueId{});
  CHECK(!tq.create(tahiti.arena, tahiti.gart, 4096));
  CHECK(compute_ring_test(tahiti.access, tq) == RingTestStatus::SubmitFailed);
}

void test_program() {
  Rig rig(Gen::Gfx7, Chip::Hawaii);
  MecModel model(rig);
  AmdSiMec mec(rig.access, rig.chip);
  CHECK(mec.start(rig.arena, rig.gart, 0x1 << 2));
  const ComputeQueueId id{1, 2, 5};
  const uint32_t key = srbm(1, 2, 5);
  // Current contents: a queue left active, control bits that must stay or go, a register the driver does not set.
  model.set(key, kActive, 1);
  model.set(key, kPqControl, 1u << 28 | 1u << 29 | 1u << 26 | 1u << 20 | 0x3F);
  model.set(key, kDoorbellControl, 1u << 28 | 1u << 29 | 1u << 31 | 0x7FFFFC);
  model.set(key, kIbControl, 0x300000);
  model.set(key, kMqdControl, 0xF0 | 0xF);
  rig.gpu.bar.poke(kCpPqWptrPollCntl, 0x80000001u);
  AmdSiComputeQueue q(rig.access, rig.chip, id);
  CHECK(q.program(&rig.doorbells, 0x10) == ComputeProgramStatus::NotCreated);
  CHECK(q.create(rig.arena, rig.gart, 1u << 16));
  CHECK(q.program(nullptr, 0x10) == ComputeProgramStatus::BadDoorbell);
  CHECK(q.program(&rig.doorbells, 0x800) == ComputeProgramStatus::BadDoorbell);   // beyond the 8 KiB doorbell window
  CHECK(!q.submit(view({0xFFFF1000u})));                                          // not programmed
  const size_t first = model.order.size();
  CHECK(q.program(&rig.doorbells, 0x11) == ComputeProgramStatus::Programmed);
  CHECK_EQ(rig.gpu.bar.peek(kSrbmGfxCntl), 0);
  CHECK_EQ(rig.gpu.bar.peek(kCpPqWptrPollCntl), 1);

  const uint64_t mqd = q.descriptor_gpu();
  const uint64_t ring = q.ring_gpu();
  const uint64_t rptr = mqd + AmdSiComputeQueue::kRptrReportOffset;
  const uint64_t wptr = mqd + AmdSiComputeQueue::kWptrShadowOffset;
  // The MQD.
  CHECK_EQ(q.mqd_word(0), 0xC0310800u);
  for (uint32_t w = 1; w <= 48; ++w) CHECK_EQ(q.mqd_word(w), (w == 23 || w == 24 || w == 26 || w == 27) ? 0xFFFFFFFFu : 0);
  CHECK_EQ(q.mqd_word(49), 0);
  CHECK_EQ(q.mqd_word(50), 0);
  CHECK_EQ(q.mqd_word(51), static_cast<uint32_t>(mqd) & 0xFFFFFFFCu);
  CHECK_EQ(q.mqd_word(52), static_cast<uint32_t>(mqd >> 32));
  CHECK_EQ(q.mqd_word(53), 1);
  CHECK_EQ(q.mqd_word(54), 0);                                    // VMID
  CHECK_EQ(q.mqd_word(58), 0x0A11);                               // quantum: enable, 1 ms, 10
  CHECK_EQ(q.mqd_word(59), static_cast<uint32_t>(ring >> 8));
  CHECK_EQ(q.mqd_word(60), static_cast<uint32_t>((ring >> 8) >> 32));
  CHECK_EQ(q.mqd_word(61), 0);                                    // the dequeue cleared the read pointer
  CHECK_EQ(q.mqd_word(62), static_cast<uint32_t>(rptr));
  CHECK_EQ(q.mqd_word(63), static_cast<uint32_t>(rptr >> 32) & 0xFFFF);
  CHECK_EQ(q.mqd_word(64), static_cast<uint32_t>(wptr));
  CHECK_EQ(q.mqd_word(65), static_cast<uint32_t>(wptr >> 32) & 0xFFFF);
  CHECK_EQ(q.mqd_word(66), 1u << 29 | 1u << 30 | 0x11u << 2);    // offset, enable; source and hit cleared; schedule-hit kept
  CHECK_EQ(q.mqd_word(67), 0);
  CHECK_EQ(q.mqd_word(68), 1u << 20 | 13 | 9u << 8 | 1u << 30 | 1u << 31);   // log2(64 KiB / 8), block 9, PRIV_STATE, KMD_QUEUE
  CHECK_EQ(q.mqd_word(72), 0x300000);                             // copied from the register
  CHECK_EQ(q.mqd_word(75), 0);                                    // dequeue request back to 0
  CHECK_EQ(q.mqd_word(85), 0xF0);                                 // VMID field cleared
  for (uint32_t w = 86; w < 128; ++w) CHECK_EQ(q.mqd_word(w), 0);
  CHECK_EQ(q.mqd_word(128), 0);
  // The registers hold the MQD's words.
  for (uint32_t w = 51; w <= 85; ++w) CHECK_EQ(model.get(key, 0xC914 + (w - 51) * 4), q.mqd_word(w));
  // The order: doorbell enable, the dequeue (request 1, request 0, rptr, wptr), words 54..85, then 51, 52, 53.
  std::vector<MecModel::Written> writes(model.order.begin() + static_cast<long>(first), model.order.end());
  CHECK_EQ(writes.size(), 1 + 4 + 32 + 3);
  if (writes.size() == 40) {
    for (const MecModel::Written& w : writes) CHECK_EQ(w.key, key);
    CHECK_EQ(writes[0].offset, kDoorbellControl);
    CHECK_EQ(writes[0].value & (1u << 30), 1u << 30);
    CHECK_EQ(writes[1].offset, kDequeue);
    CHECK_EQ(writes[1].value, 1);
    CHECK_EQ(writes[2].offset, kDequeue);
    CHECK_EQ(writes[2].value, 0);
    CHECK_EQ(writes[3].offset, kPqRptr);
    CHECK_EQ(writes[4].offset, kPqWptr);
    for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(writes[5 + i].offset, kVmid + 4 * i);
    CHECK_EQ(writes[37].offset, kMqdBase);
    CHECK_EQ(writes[38].offset, kMqdBaseHi);
    CHECK_EQ(writes[39].offset, kActive);
    CHECK_EQ(writes[39].value, 1);
  }
  CHECK(model.translate(mqd) == q.descriptor_memory().data());

  // The ring test runs through the doorbell; the shadow holds the write pointer, the report the read pointer.
  CHECK(compute_ring_test(rig.access, q) == RingTestStatus::Passed);
  CHECK_EQ(rig.gpu.bar.peek(kScratch0), 0xDEADBEEF);
  CHECK_EQ(q.write_pointer(), 16);
  CHECK_EQ(q.read_pointer(), 16);
  CHECK_EQ(model.runs, 1);
  CHECK_EQ(model.fillers, 13);
  CHECK_EQ(model.shadow_mismatch, 0);
  CHECK_EQ(model.faults, 0);
  CHECK_EQ(model.bad_packets, 0);
  CHECK_EQ(rig.doorbells.peek(0x11 * 4), 16);
  CHECK_EQ(q.free_words(), (1u << 16) / 4 - 1);

  // A halted MEC never runs it: the ring test times out.
  rig.gpu.bar.poke(kCpMecCntl, 0x40000000);
  CHECK(compute_ring_test(rig.access, q) == RingTestStatus::Timeout);
  rig.gpu.bar.poke(kCpMecCntl, 0);

  // destroy() dequeues the queue before the memory goes back.
  model.set(key, kActive, 1);
  q.destroy();
  CHECK_EQ(model.get(key, kActive), 0);
  CHECK(!q.ready());
  CHECK_EQ(rig.gpu.bar.peek(kSrbmGfxCntl), 0);
  CHECK_EQ(rig.arena.live_device_allocations(), 1);   // the EOP buffer
}

void test_dequeue_timeout_and_failures() {
  Rig rig(Gen::Gfx7, Chip::Bonaire);
  MecModel model(rig);
  AmdSiMec mec(rig.access, rig.chip);
  CHECK(mec.start(rig.arena, rig.gart, 1));
  AmdSiComputeQueue q(rig.access, rig.chip, ComputeQueueId{1, 0, 0});
  // Bad sizes and queues.
  CHECK(!q.create(rig.arena, rig.gart, 2048));
  CHECK(!q.create(rig.arena, rig.gart, 6000));
  CHECK(!q.create(rig.arena, rig.gart, 16u << 20));
  AmdSiComputeQueue bad(rig.access, rig.chip, ComputeQueueId{2, 0, 0});
  CHECK(!bad.create(rig.arena, rig.gart, 4096));
  // Every allocation failing.
  for (uint32_t n = 0; n < 2; ++n) {
    rig.arena.fail_after(n, true);
    CHECK(!q.create(rig.arena, rig.gart, 4096));
    rig.arena.clear_failures();
    CHECK(!q.ready());
    CHECK_EQ(rig.arena.live_device_allocations(), 1);
  }
  CHECK(q.create(rig.arena, rig.gart, 4096));
  model.set(srbm(1, 0, 0), kActive, 1);
  model.dequeue_never = true;
  const uint64_t before = rig.time.now_us();
  CHECK(q.program(&rig.doorbells, 0x10) == ComputeProgramStatus::DequeueTimedOut);
  CHECK(rig.time.now_us() - before >= 100000);
  CHECK_EQ(model.get(srbm(1, 0, 0), kActive), 1);   // programmed anyway
  model.dequeue_never = false;

  // A full ring: the model stalls, submissions stop when there is no room, and resume after it catches up.
  model.stalled = true;
  std::vector<uint32_t> nop(100, 0);
  nop[0] = 0xC0621000u;   // NOP with 99 body words
  int accepted = 0;
  while (q.submit(view(nop))) ++accepted;
  CHECK_EQ(accepted, 9);   // 1024 words, 112 per padded submission, one word kept back
  CHECK(q.free_words() < 112);
  model.stalled = false;
  CHECK(compute_ring_test(rig.access, q) == RingTestStatus::SubmitFailed);   // nothing ran yet: no room
  // A doorbell write (the next submission's) runs everything; after it the ring wraps around and keeps working.
  rig.doorbells.write32(0x10 * 4, q.write_pointer());
  for (int i = 0; i < 40; ++i) CHECK(compute_ring_test(rig.access, q) == RingTestStatus::Passed);
  CHECK_EQ(model.bad_packets, 0);
  CHECK_EQ(model.faults, 0);
  CHECK(!q.submit(ArrayView<const uint32_t>()));
  std::vector<uint32_t> huge(1024, 0xFFFF1000u);
  CHECK(!q.submit(view(huge)));
}

void test_threads() {
  Rig rig(Gen::Gfx7, Chip::Kabini);
  MecModel model(rig);
  AmdSiMec mec(rig.access, rig.chip);
  CHECK(mec.start(rig.arena, rig.gart, 1));
  AmdSiComputeQueue q(rig.access, rig.chip, ComputeQueueId{1, 0, 1});
  CHECK(q.create(rig.arena, rig.gart, 1u << 16));
  CHECK(q.program(&rig.doorbells, kComputeDoorbellBase) == ComputeProgramStatus::Programmed);
  constexpr int kThreads = 4, kEach = 200;
  std::atomic<int> submitted{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        const std::vector<uint32_t> packet{0xC0017900u, (kScratch0 - 0x30000) / 4, static_cast<uint32_t>(t * 1000 + i)};
        while (!q.submit(view(packet))) std::this_thread::yield();
        ++submitted;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(submitted.load(), kThreads * kEach);
  CHECK_EQ(model.uconfig_writes.load(), kThreads * kEach);
  CHECK_EQ(model.bad_packets, 0);
  CHECK_EQ(model.shadow_mismatch, 0);
  CHECK_EQ(q.read_pointer(), q.write_pointer());
}

}  // namespace

int main() {
  test_queue_ids();
  test_mec_start();
  test_program();
  test_dequeue_timeout_and_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdSiComputeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiComputeTest: all passed\n");
  return 0;
}
