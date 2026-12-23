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

// Host test of work submission on the Navi 1x graphics and compute rings (Navi1x.md 10.4, 10.6, 11.9, 11.10). Every packet word is worked
// out by hand from the document: ACQUIRE_MEM (the kernel flush and the GCR word), EVENT_WRITE and its event indices, the barrier plan of
// 11.10 for each of its branches and its packets, CONTEXT_CONTROL in its four cases and the clear-state form, INDIRECT_BUFFER and
// INDIRECT_BUFFER_CNST, the fences and the pipeline sync, the two context-save records with the GDS backup address, one whole frame with
// the COND_EXEC skip count, and every refusal (ring kinds, bad fields, a writer one word short). The submitter and the IB test run against
// the independent command-processor model (tests/FakeAmdNavi1xCp.hpp) with its buffers executed from memory: fences written, the pipeline
// sync on the previous job, an engine that never finishes, a ring that is not ready, and four threads submitting at once.
#include <stdio.h>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSubmit.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;
constexpr uint64_t kWbGpu = 0x0000004580000000ull;
constexpr uint64_t kAuxGpu = 0x0000004600000000ull;   // IBs, counters, the context-save area
constexpr uint32_t kAuxWords = 0x4000;
constexpr uint64_t kRingGpu = 0x90000000ull;
constexpr uint32_t kRingWords = 1024;

constexpr uint32_t header(uint8_t opcode, uint32_t payload) { return 0xC0000000u | (payload - 1) << 16 | uint32_t{opcode} << 8; }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// Emits into a fresh buffer of `room` words and returns what was written (empty when the writer was refused).
template <class Emit>
Words emit(uint32_t room, Emit&& f) {
  std::vector<uint32_t> buffer(room, 0xDEADDEADu);
  ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::CpGeneration::kGfx10);
  f(w);
  if (!w.ok()) return {};
  buffer.resize(w.written());
  return buffer;
}

struct Rig {
  explicit Rig(ac::RingType type = ac::RingType::kGfx, uint32_t ring_words = kRingWords)
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        aux(kAuxWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", 0x1000),
        ring_memory(ring_words, 0),
        ring(config(type), ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, wb, d.mmio, &doorbells),
        cp(ring_memory.data(), ring_words, d.bar, [this](uint64_t address) -> uint32_t* { return memory(address); }) {
    ok = ring.init() == ac::RingError::kNone;
    fences = std::make_unique<ac::AmdCoreFences>(wb, ring.fence_slot(), ac::ring_defaults(type).hw_submissions, d.time);
    cp.set_read_pointer_slot(&wb_memory[ring.rptr_slot()]);
    cp.run_ibs = true;
    cp.memory_waits = true;
    doorbells.define(0).on_write([this](uint64_t value) { cp.doorbell(value); });
    // The HDP flush of 9.4: the bus interface reports a requested bit done at once.
    d.bar.define(hardware::amd_navi1x::reg::nbio::kBifBxPfGpuHdpFlushReq).on_write([this](uint64_t value) {
      d.bar.poke(hardware::amd_navi1x::reg::nbio::kBifBxPfGpuHdpFlushDone, value);
    });
  }
  static ac::RingConfig config(ac::RingType type) {
    ac::RingConfig c;
    c.type = type;
    c.use_doorbell = true;
    c.doorbell_slot = 0;
    return c;
  }
  uint32_t* memory(uint64_t address) {
    if ((address & 3) != 0) return nullptr;
    if (address >= kWbGpu && address < kWbGpu + 4ull * wb_memory.size()) return &wb_memory[(address - kWbGpu) / 4];
    if (address >= kAuxGpu && address < kAuxGpu + 4ull * aux.size()) return &aux[(address - kAuxGpu) / 4];
    return nullptr;
  }
  ArrayView<uint32_t> aux_view(uint32_t word, uint32_t words) { return ArrayView<uint32_t>(aux.data() + word, words); }
  uint64_t fence_address() const { return ring.slot_address(ring.fence_slot()); }
  uint32_t fence_value() const { return wb_memory[ring.fence_slot()]; }

  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory;
  std::vector<uint32_t> aux;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> ring_memory;
  ac::AmdCoreRing ring;
  std::unique_ptr<ac::AmdCoreFences> fences;
  FakeAmdNavi1xCp cp;
  bool ok = false;
};

// --- ACQUIRE_MEM ----------------------------------------------------------------------------------------------------------------------

void test_acquire_mem() {
  // 10.4: engine 0, size 0xFFFFFFFF, size high 0xFFFFFF, base 0, base high 0, interval 0x0A, GCR GL2_INV|GL2_WB (14, 15) | GLM_INV|GLM_WB
  // (5, 4) | GL1_INV (9) | GLV_INV (8) | GLK_INV (7) | GLI_INV = 1.
  const Words flush = {header(0x58, 7), 0, 0xFFFFFFFFu, 0x00FFFFFFu, 0, 0, 0x0A, 0x0000C3B1u};
  CHECK(emit(8, [](auto& w) { emit_cache_flush(w, RingKind::kGfx); }) == flush);
  CHECK(emit(8, [](auto& w) { emit_cache_flush(w, RingKind::kCompute); }) == flush);
  // The pre-fetch parser engine on a graphics ring.
  CHECK(emit(8, [](auto& w) { emit_acquire_mem(w, RingKind::kGfx, gcr::kGlkInv | gcr::kGliInvAll, true); }) ==
        Words({header(0x58, 7), 1, 0xFFFFFFFFu, 0x00FFFFFFu, 0, 0, 0x0A, 0x81}));
  // Refusals: the KIQ, the parser off a graphics ring, a bit above 18, one word short.
  CHECK(emit(8, [](auto& w) { emit_cache_flush(w, RingKind::kKiq); }).empty());
  CHECK(emit(8, [](auto& w) { emit_acquire_mem(w, RingKind::kCompute, gcr::kGlvInv, true); }).empty());
  CHECK(emit(8, [](auto& w) { emit_acquire_mem(w, RingKind::kGfx, 1u << 19, false); }).empty());
  CHECK(emit(8, [](auto& w) { emit_acquire_mem(w, RingKind::kGfx, gcr::kRangeIsPa, false); }).size() == 8);
  CHECK(emit(7, [](auto& w) { emit_cache_flush(w, RingKind::kGfx); }).empty());
}

// --- EVENT_WRITE ----------------------------------------------------------------------------------------------------------------------

void test_event_write() {
  CHECK(event_index(event::kCsPartialFlush) == 4 && event_index(event::kVsPartialFlush) == 4 && event_index(event::kPsPartialFlush) == 4);
  CHECK(event_index(event::kCacheFlushAndInvTs) == 5 && event_index(event::kBottomOfPipeTs) == 5 && event_index(event::kFlushAndInvCbDataTs) == 5 &&
        event_index(event::kFlushAndInvDbDataTs) == 5);
  CHECK(event_index(event::kFlushAndInvCbMeta) == 0 && event_index(event::kFlushAndInvDbMeta) == 0);
  CHECK(event_samples(21) && event_samples(30) && event_samples(32) && event_samples(1) && event_samples(2) && event_samples(3));
  CHECK(!event_samples(7) && !event_samples(46) && !event_samples(0));
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kCompute, event::kCsPartialFlush); }) == Words({header(0x46, 1), 0x407}));
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kGfx, event::kVsPartialFlush); }) == Words({header(0x46, 1), 0x40F}));
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kGfx, event::kFlushAndInvCbMeta); }) == Words({header(0x46, 1), 46}));
  // Graphics events on compute, timestamp and sampling events, numbers above 63, the KIQ, no room.
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kCompute, event::kPsPartialFlush); }).empty());
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kCompute, event::kFlushAndInvDbMeta); }).empty());
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kGfx, event::kBottomOfPipeTs); }).empty());
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kGfx, event::kZpassDone); }).empty());
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kGfx, 64); }).empty());
  CHECK(emit(2, [](auto& w) { emit_event_write(w, RingKind::kKiq, event::kCsPartialFlush); }).empty());
  CHECK(emit(1, [](auto& w) { emit_event_write(w, RingKind::kGfx, event::kCsPartialFlush); }).empty());
}

// --- barrier ----------------------------------------------------------------------------------------------------------------------------

void test_barrier_plan() {
  // Colour and depth, a full L2 invalidate and vector reads: CACHE_FLUSH_AND_INV_TS (20) carries everything, SEQ forward.
  {
    BarrierRequest r;
    r.flush_cb = r.flush_db = r.l2_invalidate = r.vector_reads = true;
    r.wait_compute = true;   // covered by the end-of-pipe event
    const BarrierPlan p = plan_barrier(r);
    CHECK(p.meta_event == 0 && p.eop_event == 20 && p.shader_event_count == 0 && p.acquire_gcr == 0 && !p.pfp_sync);
    CHECK(p.release_gcr == (gcr::kGlvInv | gcr::kGl1Inv | gcr::kGl2Inv | gcr::kGl2Wb | gcr::kGlmInv | gcr::kGlmWb | gcr::kSeqForward));
    CHECK(gcr::to_release_mem(p.release_gcr) == 0x0070F000u);
    CHECK(barrier_words(p) == 15);
  }
  // Colour only, with the instruction and scalar caches: the meta event first (46), then 45; GLI/GLK stay in an ACQUIRE_MEM, GL1 moves.
  {
    BarrierRequest r;
    r.flush_cb = r.instruction_cache = r.scalar_reads = true;
    const BarrierPlan p = plan_barrier(r);
    CHECK(p.meta_event == 46 && p.eop_event == 45);
    CHECK(p.release_gcr == (gcr::kGl1Inv | gcr::kSeqForward));
    CHECK(p.acquire_gcr == (gcr::kGliInvAll | gcr::kGlkInv) && !p.acquire_pfp);
    CHECK(barrier_words(p) == 2 + 15 + 8);
  }
  // Depth only: 44 then 43.
  {
    BarrierRequest r;
    r.flush_db = true;
    const BarrierPlan p = plan_barrier(r);
    CHECK(p.meta_event == 44 && p.eop_event == 43 && p.release_gcr == gcr::kSeqForward && p.acquire_gcr == 0);
  }
  // A bottom-of-pipe wait alone: BOTTOM_OF_PIPE_TS (40), no shader events.
  {
    BarrierRequest r;
    r.bottom_of_pipe = r.wait_pixel = true;
    const BarrierPlan p = plan_barrier(r);
    CHECK(p.eop_event == 40 && p.shader_event_count == 0 && p.release_gcr == gcr::kSeqForward);
  }
  // No colour/depth flush: VS (15), PS (16), CS (7) partial flushes, then the ACQUIRE_MEM on the parser.
  {
    BarrierRequest r;
    r.wait_geometry = r.wait_pixel = r.wait_compute = r.vector_reads = r.parser_wait = true;
    const BarrierPlan p = plan_barrier(r);
    CHECK(p.eop_event == 0 && p.shader_event_count == 3 && p.shader_events[0] == 15 && p.shader_events[1] == 16 && p.shader_events[2] == 7);
    CHECK(p.acquire_gcr == (gcr::kGlvInv | gcr::kGl1Inv) && p.acquire_pfp && !p.pfp_sync);
    CHECK(barrier_words(p) == 6 + 8);
  }
  // Only the parser must wait: PFP_SYNC_ME.
  {
    BarrierRequest r;
    r.parser_wait = true;
    const BarrierPlan p = plan_barrier(r);
    CHECK(p.acquire_gcr == 0 && p.pfp_sync && barrier_words(p) == 2);
  }
  // The L2 metadata alone, and the L2 write-back alone.
  {
    BarrierRequest r;
    r.l2_metadata_invalidate = true;
    CHECK(plan_barrier(r).acquire_gcr == (gcr::kGlmInv | gcr::kGlmWb));
    BarrierRequest s;
    s.l2_writeback = true;
    CHECK(plan_barrier(s).acquire_gcr == (gcr::kGl2Wb | gcr::kGlmInv | gcr::kGlmWb));
    CHECK(barrier_words(plan_barrier(BarrierRequest{})) == 0);
  }
}

void test_barrier_emit() {
  constexpr uint64_t kCounter = kAuxGpu + 0x100;
  BarrierRequest r;
  r.flush_cb = r.flush_db = r.l2_invalidate = r.vector_reads = r.instruction_cache = true;
  const BarrierPlan p = plan_barrier(r);
  const Words words = emit(64, [&](auto& w) { emit_barrier(w, RingKind::kGfx, p, kCounter, 7); });
  // RELEASE_MEM: event 20 | index 5 << 8 | the moved GCR bits; DATA_SEL 1, INT_SEL 3, DST_SEL 0; address; value; 0; 0. WAIT_REG_MEM:
  // FUNCTION 3 | MEM_SPACE 1 << 4, ME; address; reference; mask; interval 4. ACQUIRE_MEM with GLI_INV.
  const Words expected = {header(0x49, 7), 0x0070F514u, 0x23000000u, lo(kCounter), hi(kCounter), 7, 0, 0,
                          header(0x3C, 6), 0x13u, lo(kCounter), hi(kCounter), 7, 0xFFFFFFFFu, 4,
                          header(0x58, 7), 0, 0xFFFFFFFFu, 0x00FFFFFFu, 0, 0, 0x0A, 1};
  CHECK(words == expected);
  CHECK(words.size() == barrier_words(p));
  // The CB-only plan starts with its meta event; the shader-wait plan writes three events and the parser ACQUIRE_MEM.
  BarrierRequest cb;
  cb.flush_cb = true;
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kGfx, plan_barrier(cb), kCounter, 1); }).at(0) == header(0x46, 1));
  BarrierRequest waits;
  waits.wait_geometry = waits.wait_compute = waits.scalar_reads = waits.parser_wait = true;
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kGfx, plan_barrier(waits), 0, 0); }) ==
        Words({header(0x46, 1), 0x40F, header(0x46, 1), 0x407, header(0x58, 7), 1, 0xFFFFFFFFu, 0x00FFFFFFu, 0, 0, 0x0A, 0x280}));
  // Compute: a bottom-of-pipe barrier is allowed; colour flushes, graphics waits and the parser are not. The KIQ never; an unaligned
  // counter, a corrupted plan and one word short are refused.
  BarrierRequest bop;
  bop.bottom_of_pipe = true;
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kCompute, plan_barrier(bop), kCounter, 1); }).size() == 15);
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kCompute, plan_barrier(cb), kCounter, 1); }).empty());
  BarrierRequest gfx_wait;
  gfx_wait.wait_pixel = true;
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kCompute, plan_barrier(gfx_wait), kCounter, 1); }).empty());
  BarrierRequest parser;
  parser.parser_wait = true;
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kCompute, plan_barrier(parser), kCounter, 1); }).empty());
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kKiq, plan_barrier(bop), kCounter, 1); }).empty());
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kGfx, plan_barrier(bop), kCounter + 2, 1); }).empty());
  BarrierPlan bad = plan_barrier(bop);
  bad.release_gcr |= gcr::kGliInvAll;
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kGfx, bad, kCounter, 1); }).empty());
  bad = plan_barrier(bop);
  bad.shader_event_count = 4;
  CHECK(emit(64, [&](auto& w) { emit_barrier(w, RingKind::kGfx, bad, kCounter, 1); }).empty());
  CHECK(emit(static_cast<uint32_t>(expected.size()) - 1, [&](auto& w) { emit_barrier(w, RingKind::kGfx, p, kCounter, 7); }).empty());
}

// --- CONTEXT_CONTROL ------------------------------------------------------------------------------------------------------------------

void test_context_control() {
  CHECK(context_control_load({true, false, false}) == 0x81018003u);
  CHECK(context_control_load({true, true, false}) == 0x91018003u);
  CHECK(context_control_load({true, true, true}) == 0x91018003u);
  CHECK(context_control_load({false, false, true}) == 0x90000000u);
  CHECK(context_control_load({false, true, false}) == 0x80000000u);
  CHECK(context_control_load({false, false, false}) == 0x80000000u);
  CHECK(emit(3, [](auto& w) { emit_context_control(w, RingKind::kGfx, {true, false, false}); }) ==
        Words({header(0x28, 2), 0x81018003u, 0}));
  CHECK(emit(3, [](auto& w) { emit_context_control(w, RingKind::kGfx, {}, true); }) == Words({header(0x28, 2), 0x80000000u, 0x80000000u}));
  CHECK(emit(3, [](auto& w) { emit_context_control(w, RingKind::kCompute, {}); }).empty());
  CHECK(emit(3, [](auto& w) { emit_context_control(w, RingKind::kKiq, {}); }).empty());
  CHECK(emit(2, [](auto& w) { emit_context_control(w, RingKind::kGfx, {}); }).empty());
}

// --- indirect buffers -------------------------------------------------------------------------------------------------------------------

void test_ib() {
  constexpr uint64_t kIb = 0x0000123456789A00ull;
  IbRequest ib{kIb, 0x40, 3, false, false, false};
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kGfx, ib); }) == Words({header(0x3F, 3), lo(kIb), hi(kIb), 0x40u | 3u << 24}));
  // Compute sets VALID (bit 23).
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kCompute, ib); }) == Words({header(0x3F, 3), lo(kIb), hi(kIb), 0x40u | 3u << 24 | 1u << 23}));
  // PRE_ENB (21) and PRE_RESUME (30) on a graphics ring; the constant engine's opcode 0x33.
  IbRequest pre = ib;
  pre.preemptible = pre.resume = true;
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kGfx, pre); }) ==
        Words({header(0x3F, 3), lo(kIb), hi(kIb), 0x40u | 3u << 24 | 1u << 21 | 1u << 30}));
  IbRequest ce = ib;
  ce.constant_engine = true;
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kGfx, ce); }).at(0) == header(0x33, 3));
  // Refusals.
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kKiq, ib); }).empty());
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kCompute, ce); }).empty());
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kCompute, pre); }).empty());
  IbRequest big = ib;
  big.size_words = 1u << 20;
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kGfx, big); }).empty());
  big.size_words = (1u << 20) - 1;
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kGfx, big); }).size() == 4);
  IbRequest vmid = ib;
  vmid.vmid = 16;
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kGfx, vmid); }).empty());
  IbRequest odd = ib;
  odd.address += 2;
  CHECK(emit(4, [&](auto& w) { emit_ib(w, RingKind::kGfx, odd); }).empty());
  CHECK(emit(3, [&](auto& w) { emit_ib(w, RingKind::kGfx, ib); }).empty());
}

// --- fences -----------------------------------------------------------------------------------------------------------------------------

void test_fences() {
  constexpr uint64_t kFence = 0x0000004580000040ull;
  // 10.4: event 0x14 | EVENT_INDEX 5 << 8 | GLM_WB (12) | GLM_INV (13) | GL2_WB (21) | SEQ (22) | CACHE_POLICY 3 << 25.
  constexpr uint32_t kEvent = 0x14u | 5u << 8 | 1u << 12 | 1u << 13 | 1u << 21 | 1u << 22 | 3u << 25;
  static_assert(kEvent == 0x06603514u);
  CHECK(emit(8, [&](auto& w) { emit_fence(w, RingKind::kGfx, kFence, 0x1234, false, true); }) ==
        Words({header(0x49, 7), kEvent, 1u << 29 | 2u << 24, lo(kFence), hi(kFence), 0x1234, 0, 0}));
  CHECK(emit(8, [&](auto& w) { emit_fence(w, RingKind::kCompute, kFence, 0x1234, false, false); }) ==
        Words({header(0x49, 7), kEvent, 1u << 29, lo(kFence), hi(kFence), 0x1234, 0, 0}));
  CHECK(emit(8, [&](auto& w) { emit_fence(w, RingKind::kGfx, kFence, 0x500000001ull, true, false); }) ==
        Words({header(0x49, 7), kEvent, 2u << 29, lo(kFence), hi(kFence), 1, 5, 0}));
  CHECK(emit(8, [&](auto& w) { emit_fence(w, RingKind::kKiq, kFence, 1, false, false); }).empty());
  CHECK(emit(8, [&](auto& w) { emit_fence(w, RingKind::kGfx, kFence + 4, 1, true, false); }).empty());   // 64-bit needs 8 bytes
  CHECK(emit(8, [&](auto& w) { emit_fence(w, RingKind::kGfx, kFence, 0x100000000ull, false, false); }).empty());
  CHECK(emit(7, [&](auto& w) { emit_fence(w, RingKind::kGfx, kFence, 1, false, false); }).empty());
  // Pipeline sync: WAIT_REG_MEM memory (1 << 4), equal (3), engine PFP (1 << 8) on graphics and ME on compute; mask all ones, interval 4.
  CHECK(emit(7, [&](auto& w) { emit_pipeline_sync(w, RingKind::kGfx, kFence, 9); }) ==
        Words({header(0x3C, 6), 0x113u, lo(kFence), hi(kFence), 9, 0xFFFFFFFFu, 4}));
  CHECK(emit(7, [&](auto& w) { emit_pipeline_sync(w, RingKind::kCompute, kFence, 9); }) ==
        Words({header(0x3C, 6), 0x13u, lo(kFence), hi(kFence), 9, 0xFFFFFFFFu, 4}));
  CHECK(emit(7, [&](auto& w) { emit_pipeline_sync(w, RingKind::kKiq, kFence, 9); }).empty());
}

// --- context-save metadata ------------------------------------------------------------------------------------------------------------

void test_csa() {
  constexpr uint64_t kCsa = 0x0000004600100000ull;
  // The GDS backup at the page-aligned tail.
  CHECK(csa_gds_backup_address({kCsa, 0x3000, 0x1000}).value_or(0) == kCsa + 0x2000);
  CHECK(csa_gds_backup_address({kCsa, 0x3800, 0x800}).value_or(0) == kCsa + 0x3000);
  CHECK(csa_gds_backup_address({kCsa, 0x2000, 0}).value_or(0) == kCsa + 0x2000);
  CHECK(csa_gds_backup_address({kCsa, 0x1000, 0}).value_or(0) == kCsa + 0x1000);
  // A tail that rounds past the end, a GDS that reaches into the metadata, an unaligned area, an area smaller than the metadata, a wrap.
  CHECK(!csa_gds_backup_address({kCsa, 0x3000, 0x800}));
  CHECK(!csa_gds_backup_address({kCsa, 0x2000, 0x1001}));
  CHECK(!csa_gds_backup_address({kCsa + 0x10, 0x3000, 0x1000}));
  CHECK(!csa_gds_backup_address({kCsa, 0xFFF, 0}));
  CHECK(!csa_gds_backup_address({0xFFFFFFFFFFFFF000ull, 0x2000, 0}));
  CHECK(!csa_gds_backup_address({0xFFFFFFFFFFFFE000ull, 0x2000, 0}));   // the end is 2^64

  const CsaLayout csa{kCsa, 0x3000, 0x1000};
  const uint64_t gds = kCsa + 0x2000;
  const Words fresh = emit(64, [&](auto& w) { emit_csa_metadata(w, RingKind::kGfx, csa); });
  CHECK(fresh.size() == kCsaMetadataWords);
  // CE record: WRITE_DATA, DST_SEL 8, WR_CONFIRM, ENGINE_SEL 2, at ce_payload (dword 0); 10 zero words.
  Words ce = {header(0x37, 13), 8u << 8 | 1u << 20 | 2u << 30, lo(kCsa), hi(kCsa)};
  ce.resize(14, 0);
  // DE record: ENGINE_SEL 1, at de_payload (dword 64, byte 256); 27 words, GDS_BACKUP_ADDRLO/HI (22, 23) = the backup address.
  Words de = {header(0x37, 30), 8u << 8 | 1u << 20 | 1u << 30, lo(kCsa + 256), hi(kCsa + 256)};
  de.resize(31, 0);
  de[4 + 22] = lo(gds);
  de[4 + 23] = hi(gds);
  Words expected = ce;
  expected.insert(expected.end(), de.begin(), de.end());
  CHECK(fresh == expected);
  // Resumed records are copied, with the GDS address kept the area's.
  std::vector<uint32_t> ce_saved(10), de_saved(27);
  for (uint32_t i = 0; i < 10; ++i) ce_saved[i] = 0x100 + i;
  for (uint32_t i = 0; i < 27; ++i) de_saved[i] = 0x200 + i;
  const Words resumed = emit(64, [&](auto& w) {
    emit_csa_metadata(w, RingKind::kGfx, csa, ArrayView<const uint32_t>(ce_saved.data(), 10), ArrayView<const uint32_t>(de_saved.data(), 27));
  });
  CHECK(resumed.size() == kCsaMetadataWords);
  if (resumed.size() == kCsaMetadataWords) {
    for (uint32_t i = 0; i < 10; ++i) CHECK(resumed[4 + i] == 0x100 + i);
    for (uint32_t i = 0; i < 27; ++i) CHECK(resumed[18 + i] == (i == 22 ? lo(gds) : i == 23 ? hi(gds) : 0x200 + i));
  }
  // Refusals: wrong resume sizes, a compute ring, a bad area, one word short.
  CHECK(emit(64, [&](auto& w) { emit_csa_metadata(w, RingKind::kGfx, csa, ArrayView<const uint32_t>(ce_saved.data(), 9)); }).empty());
  CHECK(emit(64, [&](auto& w) { emit_csa_metadata(w, RingKind::kGfx, csa, {}, ArrayView<const uint32_t>(de_saved.data(), 26)); }).empty());
  CHECK(emit(64, [&](auto& w) { emit_csa_metadata(w, RingKind::kCompute, csa); }).empty());
  CHECK(emit(64, [&](auto& w) { emit_csa_metadata(w, RingKind::kGfx, CsaLayout{kCsa, 0x3000, 0x800}); }).empty());
  CHECK(emit(kCsaMetadataWords - 1, [&](auto& w) { emit_csa_metadata(w, RingKind::kGfx, csa); }).empty());
}

// --- the frame ----------------------------------------------------------------------------------------------------------------------

std::vector<uint8_t> opcodes(const Words& words) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < words.size();) {
    out.push_back(static_cast<uint8_t>(words[i] >> 8));
    i += ((words[i] >> 16) & 0x3FFF) + 2;
  }
  return out;
}

void test_job() {
  constexpr uint64_t kFence = kWbGpu + 0x40, kCond = kWbGpu + 0x80, kCsa = 0x0000004600100000ull;
  const CsaLayout csa{kCsa, 0x3000, 0x1000};
  const IbRequest ibs[] = {{kAuxGpu, 16, 1, false, false, true}, {kAuxGpu + 0x100, 32, 1, true, false, false}};
  Navi1xJob job;
  job.kind = RingKind::kGfx;
  job.pipeline_sync = job.cond_exec = job.hdp_flush = job.context_control = job.frame_control = job.switch_buffer = true;
  job.context = {true, true, false};
  job.csa = &csa;
  job.ibs = ArrayView<const IbRequest>(ibs, 2);
  const uint32_t words = job_words(job);
  CHECK(words == 7 + 5 + 7 + 3 + 4 + kCsaMetadataWords + 8 + 8 + 2);
  const Words frame = emit(words, [&](auto& w) { emit_job(w, job, kFence, 41, 42, kCond); });
  CHECK(frame.size() == words);
  // WAIT_REG_MEM (sync), COND_EXEC, WAIT_REG_MEM (HDP), CONTEXT_CONTROL, FRAME_CONTROL, CE IB, the two records, the DE IB, FRAME_CONTROL,
  // RELEASE_MEM, SWITCH_BUFFER.
  CHECK(opcodes(frame) == std::vector<uint8_t>({0x3C, 0x22, 0x3C, 0x28, 0x90, 0x33, 0x37, 0x37, 0x3F, 0x90, 0x49, 0x8B}));
  if (frame.size() == words) {
    CHECK(frame[4] == 41);                                    // the sync waits for the previous sequence
    CHECK(frame[7] == header(0x22, 4) && frame[8] == lo(kCond) && frame[9] == hi(kCond) && frame[10] == 0);   // COND_EXEC
    // The skip count: from after the count word to the end of the fence (SWITCH_BUFFER is outside).
    CHECK(frame[11] == words - 12 - 2);
    CHECK(frame[12] == header(0x3C, 6) && frame[13] == (3u | 1u << 6 | 1u << 8));   // HDP flush: OPERATION 1, PFP
    CHECK(frame[16] == 1u && frame[17] == 1u);                // graphics pipe 0: CP0 = bit 0
    CHECK(frame[20] == 0x91018003u);
    CHECK(frame[words - 2 - 8 + 5] == 42);                    // the fence sequence
  }
  // Compute: pipe 3 is the CP2 << 3 bit; pipe 4 does not exist. Graphics-only parts are refused on compute.
  Navi1xJob compute;
  compute.kind = RingKind::kCompute;
  compute.pipe = 3;
  compute.hdp_flush = true;
  const IbRequest one[] = {{kAuxGpu, 8, 0, false, false, false}};
  compute.ibs = ArrayView<const IbRequest>(one, 1);
  const Words cframe = emit(job_words(compute), [&](auto& w) { emit_job(w, compute, kFence, 0, 1, kCond); });
  CHECK(cframe.size() == 7 + 4 + 8 && opcodes(cframe) == std::vector<uint8_t>({0x3C, 0x3F, 0x49}));
  if (cframe.size() == 19) CHECK(cframe[4] == 1u << 5 && cframe[1] == (3u | 1u << 6));   // CP2 is bit 2, so pipe 3 is bit 5; ME
  compute.pipe = 4;
  CHECK(emit(64, [&](auto& w) { emit_job(w, compute, kFence, 0, 1, kCond); }).empty());
  compute.pipe = 0;
  compute.context_control = true;
  CHECK(emit(64, [&](auto& w) { emit_job(w, compute, kFence, 0, 1, kCond); }).empty());
  // A preemptible graphics buffer without its area, the KIQ, one word short.
  Navi1xJob nocsa = job;
  nocsa.csa = nullptr;
  CHECK(emit(256, [&](auto& w) { emit_job(w, nocsa, kFence, 0, 1, kCond); }).empty());
  Navi1xJob kiq = compute;
  kiq.kind = RingKind::kKiq;
  kiq.context_control = false;
  CHECK(emit(64, [&](auto& w) { emit_job(w, kiq, kFence, 0, 1, kCond); }).empty());
  CHECK(emit(words - 1, [&](auto& w) { emit_job(w, job, kFence, 41, 42, kCond); }).empty());
}

// --- the submitter and the IB test against the CP model -----------------------------------------------------------------------------------

// An IB in the aux memory that writes `value` to aux word `slot` (WRITE_DATA, DST_SEL 5, WR_CONFIRM).
uint32_t write_ib(Rig& r, uint32_t at, uint32_t slot, uint32_t value) {
  ac::AmdCorePm4Writer w(r.aux_view(at, 16), ac::CpGeneration::kGfx10);
  w.write_memory(kAuxGpu + 4ull * slot, ArrayView<const uint32_t>(&value, 1));
  return w.written();
}

void test_submitter() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xRingSubmitter submitter(r.ring, *r.fences);
  const uint32_t size = write_ib(r, 0, 0x200, 0xABCD0001u);
  const IbRequest ib{kAuxGpu, size, 0, false, false, false};
  Navi1xJob job;
  job.ibs = ArrayView<const IbRequest>(&ib, 1);
  job.pipeline_sync = true;
  uint64_t sequence = 0;
  CHECK(submitter.submit(job, &sequence) == SubmitStatus::kOk && sequence == 1);
  CHECK(r.aux[0x200] == 0xABCD0001u && r.fence_value() == 1 && !r.cp.stalled && r.cp.bad_memory == 0 && r.cp.bad_packets == 0);
  // The first job has nothing to wait for: no WAIT_REG_MEM before its IB.
  CHECK(r.cp.packets.at(0).opcode == FakeAmdNavi1xCp::kIndirectBuffer);
  CHECK(submitter.wait(sequence, 1000) == hardware::driver::FenceStatus::Done);
  // The second job waits for the first one's fence.
  const size_t before = r.cp.packets.size();
  CHECK(submitter.submit(job, &sequence) == SubmitStatus::kOk && sequence == 2);
  CHECK(r.cp.packets.at(before).opcode == FakeAmdNavi1xCp::kWaitRegMem && r.cp.packets.at(before).words.at(4) == 1);
  CHECK(r.fence_value() == 2);
  // A job of the wrong kind, a null sequence, a ring that is not ready.
  Navi1xJob compute = job;
  compute.kind = RingKind::kCompute;
  CHECK(submitter.submit(compute, &sequence) == SubmitStatus::kBadRequest);
  CHECK(submitter.submit(job, nullptr) == SubmitStatus::kBadRequest);
  r.ring.set_ready(false);
  CHECK(submitter.submit(job, &sequence) == SubmitStatus::kNotReady);
  r.ring.set_ready(true);
  // An engine that consumes nothing: the job is submitted, its fence never arrives.
  r.cp.hang = true;
  CHECK(submitter.submit(job, &sequence) == SubmitStatus::kOk);
  CHECK(submitter.wait(sequence, 1000) == hardware::driver::FenceStatus::TimedOut);
}

void test_submitter_full_ring() {
  Rig r(ac::RingType::kGfx, 256);
  CHECK(r.ok);
  r.cp.hang = true;   // nothing is consumed, so the ring fills
  AmdNavi1xRingSubmitter submitter(r.ring, *r.fences);
  const IbRequest ib{kAuxGpu, 4, 0, false, false, false};
  Navi1xJob job;
  job.ibs = ArrayView<const IbRequest>(&ib, 1);
  uint64_t sequence = 0;
  SubmitStatus last = SubmitStatus::kOk;
  for (int i = 0; i < 32 && last == SubmitStatus::kOk; ++i) last = submitter.submit(job, &sequence);
  CHECK(last == SubmitStatus::kNoRoom);
}

void test_submitter_compute_and_threads() {
  Rig r(ac::RingType::kCompute);
  CHECK(r.ok);
  AmdNavi1xRingSubmitter submitter(r.ring, *r.fences);
  constexpr int kThreads = 4, kJobs = 50;
  for (int t = 0; t < kThreads; ++t) write_ib(r, 16 * t, 0x1000 + t, 0);
  std::vector<std::thread> threads;
  std::vector<std::vector<uint64_t>> got(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      const IbRequest ib{kAuxGpu + 64ull * t, 5, 0, false, false, false};
      Navi1xJob job;
      job.kind = RingKind::kCompute;
      job.pipe = static_cast<uint32_t>(t);
      job.hdp_flush = true;
      job.pipeline_sync = true;
      job.ibs = ArrayView<const IbRequest>(&ib, 1);
      for (int i = 0; i < kJobs; ++i) {
        uint64_t sequence = 0;
        SubmitStatus s;
        while ((s = submitter.submit(job, &sequence)) == SubmitStatus::kNoRoom) r.fences->process();
        if (s == SubmitStatus::kOk) got[t].push_back(sequence);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  std::vector<bool> seen(kThreads * kJobs + 1, false);
  size_t count = 0;
  for (const auto& list : got) {
    for (uint64_t s : list) {
      if (s < seen.size() && !seen[s]) {
        seen[s] = true;
        ++count;
      }
    }
  }
  CHECK(count == kThreads * kJobs);
  CHECK(r.d.bar.writes_to(hardware::amd_navi1x::reg::nbio::kBifBxPfGpuHdpFlushReq).size() == kThreads * kJobs);
  CHECK(r.fence_value() == kThreads * kJobs && !r.cp.stalled && r.cp.bad_memory == 0 && r.cp.bad_packets == 0);
}

void test_ib_test() {
  {
    Rig r;
    CHECK(r.ok);
    CHECK(ib_test(r.ring, *r.fences, r.aux_view(0, 16), kAuxGpu, 100) == ac::RingTestResult::kPassed);
    // The buffer is WRITE_DATA (DST_SEL 5, WR_CONFIRM) of 0xDEADBEEF; the ring ran it with INDIRECT_BUFFER and fenced it.
    CHECK(r.cp.ib_packets.size() == 1 && r.cp.ib_packets[0].words.at(1) == (5u << 8 | 1u << 20) && r.cp.ib_packets[0].words.at(4) == 0xDEADBEEFu);
    CHECK(r.cp.of(FakeAmdNavi1xCp::kIndirectBuffer).size() == 1 && r.cp.of(FakeAmdNavi1xCp::kReleaseMem).size() == 1);
  }
  {
    Rig r(ac::RingType::kCompute);
    CHECK(r.ok);
    CHECK(ib_test(r.ring, *r.fences, r.aux_view(0, 16), kAuxGpu, 100) == ac::RingTestResult::kPassed);
    CHECK((r.cp.of(FakeAmdNavi1xCp::kIndirectBuffer).at(0).words.at(3) >> 23 & 1) == 1);   // VALID on compute
  }
  // A dead engine: the fence times out and the ring is marked not ready; a second test is refused.
  {
    Rig r;
    r.cp.hang = true;
    CHECK(ib_test(r.ring, *r.fences, r.aux_view(0, 16), kAuxGpu, 10) == ac::RingTestResult::kFenceTimeout);
    CHECK(!r.ring.ready());
    CHECK(ib_test(r.ring, *r.fences, r.aux_view(0, 16), kAuxGpu, 10) == ac::RingTestResult::kNotReady);
  }
  // An engine that fences but does not run the buffer: the slot keeps its preset.
  {
    Rig r;
    r.cp.run_ibs = false;
    CHECK(ib_test(r.ring, *r.fences, r.aux_view(0, 16), kAuxGpu, 10) == ac::RingTestResult::kWrongValue);
  }
  // The KIQ runs no buffers; a buffer too small for the WRITE_DATA.
  {
    Rig r(ac::RingType::kKiq);
    CHECK(ib_test(r.ring, *r.fences, r.aux_view(0, 16), kAuxGpu, 10) == ac::RingTestResult::kBadPacket);
    Rig g;
    CHECK(ib_test(g.ring, *g.fences, g.aux_view(0, 4), kAuxGpu, 10) == ac::RingTestResult::kBadPacket);
  }
}

// A barrier inside a buffer, run end to end: the end-of-pipe RELEASE_MEM writes the counter, the WAIT_REG_MEM on it passes.
void test_barrier_on_cp() {
  Rig r;
  CHECK(r.ok);
  BarrierRequest req;
  req.flush_cb = req.flush_db = req.vector_reads = true;
  const BarrierPlan plan = plan_barrier(req);
  ac::AmdCorePm4Writer w(r.aux_view(0, 64), ac::CpGeneration::kGfx10);
  emit_barrier(w, RingKind::kGfx, plan, kAuxGpu + 4 * 0x300, 5);
  CHECK(w.ok());
  AmdNavi1xRingSubmitter submitter(r.ring, *r.fences);
  const IbRequest ib{kAuxGpu, w.written(), 0, false, false, false};
  Navi1xJob job;
  job.ibs = ArrayView<const IbRequest>(&ib, 1);
  uint64_t sequence = 0;
  CHECK(submitter.submit(job, &sequence) == SubmitStatus::kOk);
  CHECK(r.aux[0x300] == 5 && r.fence_value() == sequence && r.cp.ib_packets.size() == 2 && r.cp.bad_memory == 0);
}

}  // namespace

int main() {
  test_acquire_mem();
  test_event_write();
  test_barrier_plan();
  test_barrier_emit();
  test_context_control();
  test_ib();
  test_fences();
  test_csa();
  test_job();
  test_submitter();
  test_submitter_full_ring();
  test_submitter_compute_and_threads();
  test_ib_test();
  test_barrier_on_cp();
  if (g_failed != 0) {
    printf("AmdNavi1xSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xSubmitTest: all passed\n");
  return 0;
}
