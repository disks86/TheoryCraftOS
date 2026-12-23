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

// Host test: the job manager (docs/Hardware/Arm/MaliMidgard.md 10.1, 10.2, 10.4, 14.2, 15.1, 15.5, 16) and the GPU interrupt (14.4)
// against the job slots of FakeMaliMidgardGpu: the NEXT register sequence and JS_CONFIG (START_MMU, JOB_CHAIN_FLAG), one chain per slot on
// v4 and two on v5, completion fences in order, two chains behind one interrupt, failures with the restart of the cancelled chain, a
// failed second chain, soft stops resumed at JS_TAIL, killing a context (flagged hard stops, the NOP of a queued chain, TMIX_8438, 10673),
// the errata 8394, 8408, 8987, 10817, 10969, 6787, 10676, 8401/9510, T76X_3542, 10883 and 8316, core groups and affinity, the watchdog and
// the full reset, refused and waiting chains, bad requests, busy time, several threads, and the GPU fault and cache-clean paths.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliMidgardGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGpuInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

using namespace hardware::mali_midgard;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliMidgardGpu;
using hardware::driver::FenceStatus;
namespace r = hardware::mali_midgard::reg;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static bool no_violations(const FakeMaliMidgardGpu& gpu) {
  const std::vector<std::string> v = gpu.violations();
  for (const std::string& s : v) printf("  violation: %s\n", s.c_str());
  return v.empty();
}

static constexpr uint32_t kT860 = 0x08602000, kT720 = 0x07201010, kT620r0p1 = 0x06200010, kT620r1p0 = 0x06201000, kT600Dev = 0x69560001,
                          kT600r0p0s2 = 0x69560002, kT600r0p1 = 0x69560010, kT760r0p1 = 0x07500011;

// The address-space binder: AS n for context n's space (by order of first use), with references counted and a switch to refuse.
struct FakeBinder final : IMaliMidgardAsBinder {
  std::mutex mutex;
  std::vector<MaliMidgardAddressSpace*> spaces;
  uint32_t references[8] = {};
  BindStatus answer = BindStatus::kOk;
  uint32_t ticks = 0, tick_ends = 0;
  BindStatus acquire(MaliMidgardAddressSpace& space, uint32_t* as) override {
    std::lock_guard<std::mutex> guard(mutex);
    if (answer != BindStatus::kOk) return answer;
    uint32_t n = 0;
    while (n < spaces.size() && spaces[n] != &space) ++n;
    if (n == spaces.size()) spaces.push_back(&space);
    ++references[n % 8];
    *as = n % 8;
    return BindStatus::kOk;
  }
  void release(uint32_t as) override {
    std::lock_guard<std::mutex> guard(mutex);
    if (references[as] == 0) printf("  release of an unreferenced AS %u\n", as), ++g_failed;
    else --references[as];
  }
  bool unlock_tick(uint32_t) override { return ++ticks, true; }
  void end_unlock_ticks(uint32_t) override { ++tick_ends; }
  uint32_t held() {
    std::lock_guard<std::mutex> guard(mutex);
    uint32_t total = 0;
    for (uint32_t r2 : references) total += r2;
    return total;
  }
};

// Cache maintenance that records the fences already signalled at the time of each clean.
struct FakeCache final : IMaliMidgardCacheMaintenance {
  std::atomic<uint32_t> cleans{0};
  bool works = true;
  MaliMidgardJobManager* jobs = nullptr;
  Submission watched;
  bool watched_finished_at_clean = true;
  bool clean_invalidate_caches() override {
    ++cleans;
    if (jobs && watched.fence) watched_finished_at_clean = jobs->finished(watched);
    return works;
  }
};

struct Recorder final : IMaliMidgardJobListener {
  std::mutex mutex;
  std::vector<ChainCompletion> all;
  void chain_completed(const ChainCompletion& c) override {
    std::lock_guard<std::mutex> guard(mutex);
    all.push_back(c);
  }
  ChainCompletion last() {
    std::lock_guard<std::mutex> guard(mutex);
    return all.empty() ? ChainCompletion{} : all.back();
  }
  size_t size() {
    std::lock_guard<std::mutex> guard(mutex);
    return all.size();
  }
};

static FakeMaliMidgardGpu::Config config_for(uint32_t gpu_id, uint64_t shader_present = 0xF, uint64_t l2_present = 0x1) {
  FakeMaliMidgardGpu::Config c;
  c.gpu_id = gpu_id;
  c.shader_present = shader_present;
  c.l2_present = l2_present;
  const uint16_t product = static_cast<uint16_t>(gpu_id >> 16);
  c.pwron_during_pwroff = !(product == 0x6956 || product == 0x0620 || product == 0x0720);
  return c;
}

struct Board {
  FakeDriverTime time;
  DmaArena memory;
  FakeMaliMidgardGpu gpu;
  FakeBinder binder;
  FakeCache cache;
  Recorder recorder;
  Identity identity;
  Features features;
  MaliMidgardJobManager jobs;
  MaliMidgardAddressSpace space_a, space_b;
  explicit Board(uint32_t gpu_id = kT860, uint64_t shader_present = 0xF, uint64_t l2_present = 0x1, uint64_t cores = ~0ull, uint32_t mem_features = 1)
      : gpu(time, &memory, nullptr, with_mem(config_for(gpu_id, shader_present, l2_present), mem_features)),
        jobs(gpu.regs, time, binder, &cache),
        space_a(memory),
        space_b(memory) {
    CHECK(identify(gpu_id, &identity));
    FeatureRegisters fr;
    fr.gpu_id = gpu_id;
    fr.shader_present = shader_present;
    fr.l2_present = l2_present;
    fr.tiler_present = 1;
    fr.js_present = 7;
    fr.mem_features = mem_features;
    fr.mmu_features = 0x2830;
    fr.as_present = 0xFF;
    for (uint32_t i = 0; i < 3; ++i) fr.js_features[i] = gpu_config().js_features[i];
    features = decode_features(fr);
    jobs.configure(identity, features, cores & shader_present);
    jobs.set_listener(&recorder);
    cache.jobs = &jobs;
    gpu.regs.write32(r::kJobIrqMask, MaliMidgardJobManager::kJobIrqAll);   // as the bring-up leaves it (7 step 10)
    jobs.set_running(true);
  }
  static FakeMaliMidgardGpu::Config with_mem(FakeMaliMidgardGpu::Config c, uint32_t mem) {
    c.mem_features = mem;
    return c;
  }
  static FakeMaliMidgardGpu::Config gpu_config() { return FakeMaliMidgardGpu::Config(); }
  ChainRequest request(ChainKind kind, uint64_t head, uint32_t context = 1, MaliMidgardAddressSpace* space = nullptr) {
    ChainRequest q;
    q.space = space ? space : &space_a;
    q.head = head;
    q.kind = kind;
    q.context = context;
    q.uses_tiler = kind == ChainKind::kVertexTiler;
    return q;
  }
  Submission submit(const ChainRequest& q) {
    Submission s;
    CHECK(jobs.submit(q, &s) == JobStatus::kOk);
    return s;
  }
  // The "job" line: the fast routine, then the thread half (as DeferredWork would run it).
  uint32_t interrupt() {
    if (!jobs.top_half()) return 0;
    CHECK(gpu.regs.peek(r::kJobIrqMask) == 0);
    return jobs.bottom_half();
  }
  FenceStatus status(const Submission& s) { return jobs.wait(s, 0); }
};

static void test_submission_v5() {
  Board board;   // T860: job-chain disambiguation, two chains per slot
  const Submission a = board.submit(board.request(ChainKind::kFragment, 0x10000));
  const Submission b = board.submit(board.request(ChainKind::kFragment, 0x10040));
  CHECK(a.slot == 0 && b.slot == 0 && a.fence == 1 && b.fence == 2);
  CHECK(board.jobs.in_hardware(0) == 2 && board.gpu.slot_running(0) && board.gpu.slot_queued(0));
  // 10.2: HEAD, AFFINITY, CONFIG of NEXT then START; 0x0008_3300 | flag << 11 | as.
  const auto starts = board.gpu.starts();
  CHECK(starts.size() == 1 && starts[0].head == 0x10000 && starts[0].affinity == 0xF && starts[0].config == 0x00083300);
  CHECK(board.gpu.regs.peek(r::slot_base(0) + r::kJsConfigNext) == (0x00083300u | (1u << 11)));
  const auto writes = board.gpu.regs.writes();
  std::vector<uint64_t> order;
  for (const auto& w : writes)
    if (w.offset >= r::slot_base(0) + r::kJsHeadNextLo && w.offset <= r::slot_base(0) + r::kJsCommandNext) order.push_back(w.offset - r::slot_base(0));
  CHECK(order.size() == 12 && order[0] == r::kJsHeadNextLo && order[1] == r::kJsHeadNextHi && order[2] == r::kJsAffinityNextLo &&
        order[4] == r::kJsConfigNext && order[5] == r::kJsCommandNext);
  // A third chain waits in software.
  const Submission c = board.submit(board.request(ChainKind::kFragment, 0x10080));
  CHECK(board.jobs.queued(0) == 3 && board.jobs.in_hardware(0) == 2);
  // The first completes: its fence, then the third goes to NEXT with the flag back at 0.
  CHECK(board.gpu.complete(0));
  CHECK(board.interrupt() == 1);
  CHECK(board.status(a) == FenceStatus::Done && board.status(b) == FenceStatus::TimedOut);
  CHECK(board.gpu.regs.peek(r::kJobIrqMask) == 0x00070007);
  CHECK(board.jobs.in_hardware(0) == 2 && (board.gpu.regs.peek(r::slot_base(0) + r::kJsConfigNext) & (1u << 11)) == 0);
  CHECK(board.gpu.slot_head(0) == 0x10040 && (board.gpu.slot_config(0) & (1u << 11)) != 0);
  // Two chains finish behind one interrupt: JS_STATE shows nothing left, so both are retired.
  CHECK(board.gpu.complete(0) && board.gpu.complete(0));
  CHECK(board.interrupt() == 2);
  CHECK(board.status(b) == FenceStatus::Done && board.status(c) == FenceStatus::Done && board.jobs.idle());
  CHECK(board.binder.held() == 0);
  CHECK(board.recorder.size() == 3 && board.recorder.last().outcome == ChainOutcome::kDone && board.recorder.last().fence == c.fence);
  // Vertex/tiler chains go to slot 1, compute (one core group) to slot 1 too.
  CHECK(board.submit(board.request(ChainKind::kVertexTiler, 0x20000)).slot == 1);
  CHECK(board.submit(board.request(ChainKind::kCompute, 0x30000)).slot == 1);
  CHECK(!board.jobs.top_half());   // nothing pending: not ours
  CHECK(no_violations(board.gpu));
}

static void test_submission_v4() {
  Board board(kT720);   // v4, 10649 (START_MMU), no XAFFINITY
  const Submission a = board.submit(board.request(ChainKind::kVertexTiler, 0x10000));
  const Submission b = board.submit(board.request(ChainKind::kVertexTiler, 0x10040));
  // One chain per slot on v4: the second waits until the first is gone.
  CHECK(board.jobs.in_hardware(1) == 1 && !board.gpu.slot_queued(1));
  const auto starts = board.gpu.starts();
  CHECK(starts.size() == 1 && starts[0].config == (0x00083300u | (1u << 10)));   // START_MMU, no JOB_CHAIN_FLAG
  CHECK((starts[0].affinity & 1) != 0);
  CHECK(board.gpu.complete(1) && board.interrupt() == 1);
  CHECK(board.status(a) == FenceStatus::Done && board.gpu.slot_running(1));
  CHECK((board.gpu.slot_config(1) & (1u << 11)) == 0);   // no flag on v4 either for the second chain
  // A stop on v4 uses the plain commands.
  CHECK(board.jobs.soft_stop(1));
  const auto commands = board.gpu.slot_commands(1);
  CHECK(commands.size() == 1 && commands[0] == r::kJsCommandSoftStop);
  CHECK(board.interrupt() == 0);   // STOPPED: back to waiting and started again at JS_TAIL
  CHECK(board.gpu.slot_head(1) == 0x10080 && board.status(b) == FenceStatus::TimedOut);
  CHECK(board.gpu.complete(1) && board.interrupt() == 1 && board.status(b) == FenceStatus::Done);
  board.jobs.kill_context(7);   // nothing of context 7
  CHECK(no_violations(board.gpu));
}

static void test_failures() {
  Board board;
  const Submission a = board.submit(board.request(ChainKind::kFragment, 0x10000));
  const Submission b = board.submit(board.request(ChainKind::kFragment, 0x10040));
  // The current chain faults (DATA_INVALID_FAULT): NOP to NEXT, the fault reported with JS_HEAD, then the cancelled chain restarted.
  CHECK(board.gpu.complete(0, r::kExceptionDataInvalidFault, 0x10020));
  CHECK(board.interrupt() == 1);
  CHECK(board.status(a) == FenceStatus::Failed);
  const ChainCompletion fault = board.recorder.last();
  CHECK(fault.outcome == ChainOutcome::kFault && fault.code == r::kExceptionDataInvalidFault && fault.fault_head == 0x10020);
  const auto next_writes = board.gpu.regs.writes_to(r::slot_base(0) + r::kJsCommandNext);
  CHECK(next_writes.size() == 4 && next_writes[2] == r::kJsCommandNop && next_writes[3] == r::kJsCommandStart);
  CHECK(board.gpu.slot_running(0) && board.gpu.slot_head(0) == 0x10040);
  // The second chain is done, and a third fails after it within the same interrupt (DONE and FAILED): the first done, the second failed.
  const Submission c = board.submit(board.request(ChainKind::kFragment, 0x10080));
  CHECK(board.gpu.complete(0) && board.gpu.complete(0, r::kExceptionJobBusFault));
  CHECK(board.interrupt() == 2);
  CHECK(board.status(b) == FenceStatus::Done && board.status(c) == FenceStatus::Failed && board.recorder.last().code == r::kExceptionJobBusFault);
  // 10673: FAILED with NOT_STARTED is a termination.
  const Submission d = board.submit(board.request(ChainKind::kFragment, 0x100C0));
  CHECK(board.gpu.complete(0, r::kExceptionNotStartedOk) && board.interrupt() == 1);
  CHECK(board.status(d) == FenceStatus::Failed && board.recorder.last().outcome == ChainOutcome::kCancelled &&
        board.recorder.last().code == r::kExceptionTerminated);
  // A stale FAILED bit with nothing recorded changes nothing.
  board.gpu.regs.poke_bits(r::kJobIrqRawstat, 1u << 17);
  CHECK(board.interrupt() == 0 && board.jobs.idle());
  CHECK(board.binder.held() == 0);
  CHECK(no_violations(board.gpu));
}

static void test_soft_stop_resume() {
  Board board;
  const Submission a = board.submit(board.request(ChainKind::kCompute, 0x40000));
  const Submission b = board.submit(board.request(ChainKind::kCompute, 0x40100));
  CHECK(board.jobs.soft_stop(1));
  CHECK(board.gpu.slot_commands(1).back() == r::kJsCommandSoftStop0);   // the flag of the current chain (0)
  CHECK(board.interrupt() == 0);
  // The stopped chain resumes at JS_TAIL ahead of the cancelled one, and keeps its fence.
  CHECK(board.gpu.slot_head(1) == 0x40040 && board.jobs.in_hardware(1) == 2 && board.status(a) == FenceStatus::TimedOut);
  CHECK(board.gpu.complete(1) && board.gpu.complete(1) && board.interrupt() == 2);
  CHECK(board.status(a) == FenceStatus::Done && board.status(b) == FenceStatus::Done);
  CHECK(!board.jobs.soft_stop(1) && !board.jobs.soft_stop(5));   // nothing runs, no such slot
  CHECK(board.binder.held() == 0);
  CHECK(no_violations(board.gpu));
}

static void test_kill_context() {
  Board board;
  // Slot 0: context 1 current, context 2 queued, context 1 waiting, context 2 waiting.
  const Submission a = board.submit(board.request(ChainKind::kFragment, 0x10000, 1));
  const Submission b = board.submit(board.request(ChainKind::kFragment, 0x10040, 2, &board.space_b));
  const Submission c = board.submit(board.request(ChainKind::kFragment, 0x10080, 1));
  const Submission d = board.submit(board.request(ChainKind::kFragment, 0x100C0, 2, &board.space_b));
  board.jobs.kill_context(2);
  // The queued chain of context 2 was not taken: NOP, no stop; the current chain of context 1 is untouched.
  CHECK(board.gpu.slot_commands(0).empty() && !board.gpu.slot_queued(0) && board.jobs.in_hardware(0) == 1);
  CHECK(board.gpu.complete(0) && board.interrupt() >= 1);
  CHECK(board.status(a) == FenceStatus::Done && board.status(b) == FenceStatus::Failed);
  CHECK(board.gpu.slot_running(0) && board.gpu.slot_head(0) == 0x10080);   // c runs; d (killed) waits for the front
  // Kill context 1: c is current with flag 0 (it took the sequence after b's): HARD_STOP_n of its flag.
  board.jobs.kill_context(1);
  const uint32_t stop = board.gpu.slot_commands(0).back();
  CHECK(stop == r::kJsCommandHardStop0 || stop == r::kJsCommandHardStop1);
  CHECK(board.interrupt() == 2);   // c terminated, then d completes as cancelled from the front
  CHECK(board.status(c) == FenceStatus::Failed && board.status(d) == FenceStatus::Failed && board.jobs.idle());
  CHECK(board.recorder.last().outcome == ChainOutcome::kCancelled);
  // TMIX_8438: a hard-stopped chain that reports STOPPED is a termination, not resumed.
  board.gpu.hard_stop_ignored[0] = true;
  const Submission e = board.submit(board.request(ChainKind::kFragment, 0x20000, 3));
  board.jobs.kill_context(3);
  CHECK(board.gpu.complete(0, r::kExceptionStopped) && board.interrupt() == 1);
  CHECK(board.status(e) == FenceStatus::Failed && board.recorder.last().code == r::kExceptionTerminated && board.jobs.idle());
  // A queued chain that the slot took before the NOP: it is the current one and is hard-stopped by its flag.
  board.gpu.hard_stop_ignored[0] = false;
  const Submission f = board.submit(board.request(ChainKind::kFragment, 0x30000, 4));
  const Submission g = board.submit(board.request(ChainKind::kFragment, 0x30040, 5));
  board.gpu.regs.poke(r::kJobIrqMask, 0);          // (the interrupt for f is held back)
  CHECK(board.gpu.complete(0));                    // f done, g promoted (HEAD_NEXT reads 0)
  board.jobs.kill_context(5);
  CHECK(board.gpu.slot_commands(0).back() == ((board.gpu.slot_config(0) >> 11) & 1 ? r::kJsCommandHardStop1 : r::kJsCommandHardStop0));
  board.gpu.regs.poke(r::kJobIrqMask, 0x00070007);
  CHECK(board.interrupt() == 2);
  CHECK(board.status(f) == FenceStatus::Done && board.status(g) == FenceStatus::Failed);
  CHECK(board.binder.held() == 0);
  CHECK(no_violations(board.gpu));
}

static void test_t600_stop_errata() {
  Board board(kT600Dev);   // 8394, 8408, 8987, 6787, 8401, 10969, 8316 ...
  CHECK(board.identity.has(Issue::kI8394) && board.identity.has(Issue::kI8408) && board.identity.has(Issue::kI8987));
  board.gpu.slot2_exclusive = true;
  const Submission tiler = board.submit(board.request(ChainKind::kVertexTiler, 0x10000, 1));
  // 8408: no soft stop of a tiler chain. 8394: no hard stop either; killing it lets it run and reports it cancelled.
  CHECK(!board.jobs.soft_stop(1));
  board.jobs.kill_context(1);
  CHECK(board.gpu.slot_commands(1).empty());
  CHECK(board.gpu.complete(1) && board.interrupt() == 1);
  CHECK(board.status(tiler) == FenceStatus::Failed && board.recorder.last().outcome == ChainOutcome::kCancelled);
  // 6787: a cancelled chain that ran asks for a clean before its fence is signalled.
  CHECK(board.cache.cleans == 1);
  // 8987: compute only on slot 2, never with slots 0 and 1.
  const Submission frag = board.submit(board.request(ChainKind::kFragment, 0x20000, 2));
  ChainRequest compute = board.request(ChainKind::kCompute, 0x30000, 2);
  const Submission comp = board.submit(compute);
  CHECK(comp.slot == 2 && !board.gpu.slot_running(2));
  const Submission frag2 = board.submit(board.request(ChainKind::kFragment, 0x20040, 2));
  CHECK(board.gpu.complete(0) && board.interrupt() == 1);   // slot 0 empty: slot 2's turn (frag2 waits)
  CHECK(board.status(frag) == FenceStatus::Done && board.gpu.slot_running(2) && !board.gpu.slot_running(0));
  CHECK(board.gpu.complete(2) && board.interrupt() == 1);   // then slots 0 and 1 again
  CHECK(board.status(comp) == FenceStatus::Done && board.gpu.slot_running(0));
  CHECK(board.gpu.complete(0) && board.interrupt() == 1 && board.status(frag2) == FenceStatus::Done);
  // 8401/9510: a hard stop asks for a soft reset. 8316: UNLOCK ticks while a soft-stopped chain is on its slot.
  const Submission frag3 = board.submit(board.request(ChainKind::kFragment, 0x20080, 3));
  board.jobs.kill_context(3);
  CHECK(board.interrupt() == 1 && board.status(frag3) == FenceStatus::Failed);
  CHECK((board.jobs.reset_reasons() & kResetAfterHardStop) != 0 && board.jobs.tick() == TickResult::kResetNeeded);
  board.jobs.begin_reset();
  board.jobs.end_reset();
  CHECK(board.jobs.reset_reasons() == 0);
  board.gpu.soft_stop_ignored[0] = true;
  board.submit(board.request(ChainKind::kFragment, 0x200C0, 4));
  CHECK(board.jobs.soft_stop(0) && board.binder.ticks == 1);
  CHECK(board.jobs.tick() == TickResult::kRunning && board.binder.ticks == 2);
  CHECK(board.gpu.complete(0) && board.interrupt() == 1 && board.binder.tick_ends == 1);
  CHECK(board.binder.held() == 0);
  CHECK(no_violations(board.gpu));
}

static void test_tile_range_errata() {
  {
    // 10817 (T620 r0p1): a soft-stopped fragment chain failing with TILE_RANGE_FAULT had finished.
    Board board(kT620r0p1);
    CHECK(board.identity.has(Issue::kI10817));
    board.gpu.soft_stop_ignored[0] = true;
    const Submission a = board.submit(board.request(ChainKind::kFragment, 0x10000));
    CHECK(board.jobs.soft_stop(0));
    CHECK(board.gpu.complete(0, r::kExceptionTileRangeFault) && board.interrupt() == 1);
    CHECK(board.status(a) == FenceStatus::Done && board.recorder.last().code == r::kExceptionDone);
    // Without the soft stop it is a fault.
    const Submission b = board.submit(board.request(ChainKind::kFragment, 0x10040));
    CHECK(board.gpu.complete(0, r::kExceptionTileRangeFault) && board.interrupt() == 1 && board.status(b) == FenceStatus::Failed);
    CHECK(no_violations(board.gpu));
  }
  {
    // 10969 (T600 r0p0 status 2): the faulting tile is clamped into the bounding box, copied to the restart index, and the job runs once more.
    Board board(kT600r0p0s2);
    CHECK(board.identity.has(Issue::kI10969) && !board.identity.has(Issue::kI10817));
    uint32_t words[jobs::kFragmentJobWordsV4] = {};
    jobs::FragmentJob job;
    job.header.index = 1;
    job.min_x = 2, job.min_y = 3, job.max_x = 10, job.max_y = 12;
    job.framebuffer = 0x5000000;
    CHECK(jobs::encode_fragment_job(Words(words, jobs::kFragmentJobWordsV4), 4, job));
    words[2] = (40u << 16) | 1u;   // the GPU reports tile (1, 40): outside the box
    words[0] = r::kExceptionTileRangeFault;
    board.gpu.soft_stop_ignored[0] = true;
    ChainRequest q = board.request(ChainKind::kFragment, 0x10000);
    q.fragment_descriptor = Words(words, jobs::kFragmentJobWordsV4);
    const Submission a = board.submit(q);
    CHECK(board.jobs.soft_stop(0));
    CHECK(board.gpu.complete(0, r::kExceptionTileRangeFault) && board.interrupt() == 0);
    CHECK(words[1] == ((12u << 16) | 2u) && words[2] == 0 && words[0] == r::kExceptionStopped);
    CHECK(board.gpu.slot_running(0) && board.gpu.slot_head(0) == 0x10000 && board.gpu.starts().size() == 2);
    // A second TILE_RANGE_FAULT after the soft stop of the rerun: no more reruns.
    CHECK(board.jobs.soft_stop(0));
    CHECK(board.gpu.complete(0, r::kExceptionTileRangeFault) && board.interrupt() == 1 && board.status(a) == FenceStatus::Failed);
    // Without a descriptor view the fault is reported.
    const Submission b = board.submit(board.request(ChainKind::kFragment, 0x10040));
    CHECK(board.jobs.soft_stop(0) && board.gpu.complete(0, r::kExceptionTileRangeFault) && board.interrupt() == 1);
    CHECK(board.status(b) == FenceStatus::Failed);
    CHECK(no_violations(board.gpu));
  }
}

static void test_cache_errata() {
  {
    // 6787 (T600 r0p1): the clean comes before the failed chain's fence.
    Board board(kT600r0p1);
    const Submission a = board.submit(board.request(ChainKind::kFragment, 0x10000));
    board.cache.watched = a;
    CHECK(board.gpu.complete(0, r::kExceptionJobReadFault) && board.interrupt() == 1);
    CHECK(board.cache.cleans == 1 && !board.cache.watched_finished_at_clean && board.status(a) == FenceStatus::Failed);
    // A done chain needs none.
    board.submit(board.request(ChainKind::kFragment, 0x10040));
    CHECK(board.gpu.complete(0) && board.interrupt() == 1 && board.cache.cleans == 1);
    // A clean that does not complete: a reset is due, and the chains it covered are failed.
    board.cache.works = false;
    const Submission c = board.submit(board.request(ChainKind::kFragment, 0x10080));
    CHECK(board.gpu.complete(0, r::kExceptionJobReadFault) && board.interrupt() == 1);
    CHECK(board.status(c) == FenceStatus::Failed && (board.jobs.reset_reasons() & kResetCacheClean) != 0);
    CHECK(no_violations(board.gpu));
  }
  {
    // 10676 (T620 r0p1) with two core groups: a chain on group 1 only is followed by a clean; slot 1 and 2 masks never overlap.
    Board board(kT620r0p1, 0x33, 0x11);   // group 0: cores 0, 1; group 1: cores 4, 5
    CHECK(board.features.core_groups == 2);
    ChainRequest q = board.request(ChainKind::kCompute, 0x40000);
    q.coherent_group = true;
    const Submission a = board.submit(q);
    const Submission b = board.submit(q);
    CHECK(a.slot == 1 && b.slot == 2);
    const auto starts = board.gpu.starts();
    CHECK(starts.size() == 2 && starts[0].affinity == 0x3 && starts[1].affinity == 0x30);
    CHECK(board.gpu.complete(1) && board.interrupt() == 1 && board.cache.cleans == 0 && board.status(a) == FenceStatus::Done);
    CHECK(board.gpu.complete(2) && board.interrupt() == 1 && board.cache.cleans == 1 && board.status(b) == FenceStatus::Done);
    // Non-coherent compute and vertex/tiler on slot 1 also keep to group 0 while slot 2 exists; fragment work takes every core.
    CHECK(board.jobs.affinity_for(board.request(ChainKind::kVertexTiler, 0x1000), 1) == 0x3);
    CHECK(board.jobs.affinity_for(board.request(ChainKind::kFragment, 0x1000), 0) == 0x33);
    CHECK(no_violations(board.gpu));
  }
}

static void test_reset_errata_t760() {
  Board board(kT760r0p1);   // T76X_3542
  CHECK(board.identity.has(Issue::kT76x3542));
  ChainRequest q = board.request(ChainKind::kFragment, 0x10000, 1);
  q.writes_afbc = true;
  board.submit(q);
  board.jobs.kill_context(1);
  CHECK(board.interrupt() == 1 && (board.jobs.reset_reasons() & kResetAfbcHardStop) != 0);
  CHECK(no_violations(board.gpu));
  // Without AFBC no reset.
  Board other(kT760r0p1);
  other.submit(other.request(ChainKind::kFragment, 0x10000, 1));
  other.jobs.kill_context(1);
  CHECK(other.interrupt() == 1 && other.jobs.reset_reasons() == 0);
}

static void test_10883() {
  Board board;   // every Midgard part has 10883
  CHECK(board.identity.has(Issue::kI10883));
  const Submission a = board.submit(board.request(ChainKind::kFragment, 0x10000));
  const Submission b = board.submit(board.request(ChainKind::kFragment, 0x10040));
  board.gpu.lose_done_irq[0] = true;
  CHECK(board.gpu.complete(0));   // no DONE bit; b runs with JS_STATUS 0
  CHECK(!board.jobs.top_half());
  CHECK(board.jobs.tick() == TickResult::kRunning);
  CHECK(board.status(a) == FenceStatus::Done && board.status(b) == FenceStatus::TimedOut && board.jobs.in_hardware(0) == 1);
  CHECK(board.gpu.complete(0) && board.interrupt() == 1 && board.status(b) == FenceStatus::Done);
  CHECK(no_violations(board.gpu));
}

static void test_watchdog_reset() {
  Board board;
  const Submission hung = board.submit(board.request(ChainKind::kFragment, 0x10000));
  const Submission behind = board.submit(board.request(ChainKind::kFragment, 0x10040));
  const Submission compute = board.submit(board.request(ChainKind::kCompute, 0x20000));
  board.time.advance(100'000);
  CHECK(board.jobs.tick() == TickResult::kRunning);
  board.gpu.soft_stop_ignored[0] = true;   // the fragment chain does not stop
  board.time.advance(MaliMidgardJobManager::kWatchdogUs);
  CHECK(board.jobs.tick() == TickResult::kResetNeeded && (board.jobs.reset_reasons() & kResetWatchdog) != 0);
  // Steps 1 to 6: mask, NOP and SOFT_STOP on every busy slot, the drain poll (slot 0 never drains: 10 ms), collection.
  const uint64_t before = board.time.now_us();
  board.jobs.begin_reset();
  CHECK(board.gpu.regs.peek(r::kJobIrqMask) == 0);
  CHECK(board.gpu.slot_commands(0).back() == r::kJsCommandSoftStop && board.gpu.slot_commands(1).back() == r::kJsCommandSoftStop);
  CHECK(board.time.now_us() - before >= MaliMidgardJobManager::kDrainLimitUs);
  CHECK(board.status(hung) == FenceStatus::Failed && board.recorder.last().outcome == ChainOutcome::kTimedOut);
  CHECK(board.status(behind) == FenceStatus::TimedOut && board.status(compute) == FenceStatus::TimedOut);
  CHECK(board.binder.held() == 0 && board.jobs.in_hardware(0) == 0 && board.jobs.in_hardware(1) == 0);
  // No interrupt is handled during the reset.
  CHECK(!board.jobs.top_half());
  // Step 7: the GPU reset (the device's part).
  board.gpu.regs.write32(r::kGpuCommand, r::kGpuCommandSoftReset);
  // Step 8: the innocent chains again (the compute chain from JS_TAIL: it was soft-stopped), then the mask.
  board.gpu.soft_stop_ignored[0] = false;
  board.jobs.end_reset();
  CHECK(board.gpu.regs.peek(r::kJobIrqMask) == 0x00070007);
  CHECK(board.gpu.slot_head(0) == 0x10040 && board.gpu.slot_head(1) == 0x20040);
  CHECK(board.gpu.complete(0) && board.gpu.complete(1) && board.interrupt() == 2);
  CHECK(board.status(behind) == FenceStatus::Done && board.status(compute) == FenceStatus::Done);
  // A guilty slot given by the device (a GPU fault) without a watchdog.
  const Submission x = board.submit(board.request(ChainKind::kFragment, 0x50000));
  board.gpu.soft_stop_ignored[0] = true;
  board.jobs.begin_reset(1u << 0);
  board.jobs.end_reset();
  CHECK(board.status(x) == FenceStatus::Failed);
  // abandon_all fails what is left.
  board.gpu.soft_stop_ignored[0] = false;
  const Submission y = board.submit(board.request(ChainKind::kFragment, 0x60000));
  const Submission z = board.submit(board.request(ChainKind::kFragment, 0x60040));
  board.jobs.abandon_all();
  CHECK(board.status(y) == FenceStatus::Failed && board.status(z) == FenceStatus::Failed && board.jobs.idle() && board.binder.held() == 0);
  CHECK(no_violations(board.gpu));
}

static void test_affinity() {
  {
    Board board;   // T860: XAFFINITY
    ChainRequest q = board.request(ChainKind::kVertexTiler, 0x1000);
    q.tiler_only = true;
    CHECK(board.jobs.affinity_for(q, 1) == 0);
    const Submission s = board.submit(q);
    CHECK(board.gpu.starts().back().affinity == 0 && s.slot == 1);
    CHECK(board.gpu.complete(1) && board.interrupt() == 1);
  }
  {
    Board board(kT720, 0xE);   // v4 without core 0 among the available cores: a tiler chain cannot run
    CHECK(board.jobs.affinity_for(board.request(ChainKind::kVertexTiler, 0x1000), 1) == 0xE);
    ChainRequest q = board.request(ChainKind::kVertexTiler, 0x1000);
    q.tiler_only = true;
    Submission s;
    CHECK(board.jobs.submit(q, &s) == JobStatus::kNoCores);
  }
  {
    Board board(kT720, 0xF, 0x1, 0x6);   // only cores 1 and 2 powered: a tiler chain gets nothing for core 0
    Submission s;
    ChainRequest q = board.request(ChainKind::kVertexTiler, 0x1000);
    CHECK(board.jobs.affinity_for(q, 1) == 0x6);
    q.tiler_only = true;
    CHECK(board.jobs.submit(q, &s) == JobStatus::kNoCores);
  }
  {
    // Two groups on a v5 part with GROUPS_L2_COHERENT clear: a coherent group is one core (15.1 point 2).
    Board board(kT860, 0xFF, 0x11, ~0ull, 0);
    ChainRequest q = board.request(ChainKind::kCompute, 0x1000);
    q.coherent_group = true;
    CHECK(board.jobs.affinity_for(q, 1) == 0x1 && board.jobs.affinity_for(q, 2) == 0x2);
    q.coherent_group = false;
    CHECK(board.jobs.affinity_for(q, 1) == 0x0F && board.jobs.affinity_for(q, 2) == 0xF0);
  }
  {
    // Two groups, only the first powered (MaliMidgardControl's default): one group in use, no slot 2.
    Board board(kT860, 0xFF, 0x11, 0x0F);
    ChainRequest q = board.request(ChainKind::kCompute, 0x1000);
    CHECK(board.jobs.choose_slot(q) == 1 && board.jobs.affinity_for(q, 1) == 0x0F);
  }
}

static void test_refusals() {
  Board board;
  Submission s;
  ChainRequest q = board.request(ChainKind::kFragment, 0x10000);
  ChainRequest bad = q;
  bad.space = nullptr;
  CHECK(board.jobs.submit(bad, &s) == JobStatus::kBadRequest);
  bad = q;
  bad.head = 0x10020;
  CHECK(board.jobs.submit(bad, &s) == JobStatus::kBadRequest);
  bad.head = 0;
  CHECK(board.jobs.submit(bad, &s) == JobStatus::kBadRequest);
  bad.head = 1ull << 48;
  CHECK(board.jobs.submit(bad, &s) == JobStatus::kBadRequest);
  bad = q;
  bad.tiler_only = true;
  CHECK(board.jobs.submit(bad, &s) == JobStatus::kBadRequest);
  CHECK(board.jobs.submit(q, nullptr) == JobStatus::kBadRequest);
  {
    MaliMidgardJobManager unconfigured(board.gpu.regs, board.time, board.binder, nullptr);
    CHECK(unconfigured.submit(q, &s) == JobStatus::kNotConfigured && unconfigured.tick() == TickResult::kIdle);
  }
  // A slot that does not accept the kind (JSn_FEATURES): a fragment job on slot 0 needs bit 9.
  {
    Board limited;
    FeatureRegisters fr;
    fr.gpu_id = kT860;
    fr.shader_present = 0xF;
    fr.l2_present = 1;
    fr.tiler_present = 1;
    fr.js_present = 7;
    fr.js_features[0] = 0x6;
    fr.js_features[1] = 0xB6;
    limited.jobs.configure(limited.identity, decode_features(fr), 0xF);
    CHECK(limited.jobs.submit(limited.request(ChainKind::kFragment, 0x1000), &s) == JobStatus::kBadRequest);
    CHECK(limited.jobs.submit(limited.request(ChainKind::kCompute, 0x1000), &s) == JobStatus::kOk && s.slot == 1);
  }
  // The queue of a slot is bounded.
  for (uint32_t n = 0; n < MaliMidgardJobManager::kSlotQueueDepth; ++n) CHECK(board.jobs.submit(board.request(ChainKind::kFragment, 0x100000 + 64 * n), &s) == JobStatus::kOk);
  CHECK(board.jobs.submit(q, &s) == JobStatus::kQueueFull);
  board.jobs.abandon_all();
  CHECK(board.jobs.idle() && !board.gpu.slot_running(0) && !board.gpu.slot_queued(0));
  CHECK(board.interrupt() == 0);   // the stopped chain's FAILED bit: nothing recorded any more
  // A faulted space: its chain is refused (never started).
  board.space_b.set_faulted(true);
  const Submission r1 = board.submit(board.request(ChainKind::kFragment, 0x10000, 2, &board.space_b));
  CHECK(board.status(r1) == FenceStatus::Failed && board.recorder.last().outcome == ChainOutcome::kRefused);
  board.space_b.set_faulted(false);
  // Every AS busy: the chain waits and goes once the binder answers again.
  board.binder.answer = BindStatus::kBusy;
  const Submission w = board.submit(q);
  CHECK(board.jobs.in_hardware(0) == 0 && board.jobs.queued(0) == 1);
  board.binder.answer = BindStatus::kOk;
  CHECK(board.jobs.tick() == TickResult::kRunning && board.jobs.in_hardware(0) == 1);
  CHECK(board.gpu.complete(0) && board.interrupt() == 1 && board.status(w) == FenceStatus::Done);
  // An AS command timeout asks for a reset; a space without page tables is never runnable.
  board.binder.answer = BindStatus::kTimeout;
  board.submit(q);
  CHECK((board.jobs.reset_reasons() & kResetAddressSpace) != 0);
  board.binder.answer = BindStatus::kNotReady;
  CHECK(board.jobs.tick() == TickResult::kResetNeeded);
  CHECK(board.jobs.idle() && board.recorder.last().outcome == ChainOutcome::kCancelled);
  board.binder.answer = BindStatus::kOk;
  // Not running (suspended): chains wait; the fast routine ignores the line.
  board.jobs.set_running(false);
  const Submission p = board.submit(q);
  CHECK(board.jobs.in_hardware(0) == 0 && !board.jobs.top_half() && board.jobs.bottom_half() == 0);
  board.jobs.set_running(true);
  CHECK(board.jobs.in_hardware(0) == 1 && board.gpu.complete(0) && board.interrupt() == 1 && board.status(p) == FenceStatus::Done);
  CHECK(strcmp(job_status_name(JobStatus::kNoCores), "unknown") != 0 && strcmp(chain_outcome_name(ChainOutcome::kRefused), "unknown") != 0);
  CHECK(no_violations(board.gpu));
}

static void test_busy_time() {
  Board board;
  const uint64_t t0 = board.time.now_us();
  CHECK(board.jobs.take_busy_us() == 0);
  board.submit(board.request(ChainKind::kFragment, 0x10000));
  board.time.advance(30'000);
  CHECK(board.jobs.take_busy_us() == 30'000);
  board.time.advance(10'000);
  CHECK(board.gpu.complete(0) && board.interrupt() == 1);
  board.time.advance(50'000);
  CHECK(board.jobs.take_busy_us() == 10'000 && board.jobs.idle());
  const uint64_t activity = board.jobs.last_activity_us();
  CHECK(activity == t0 + 40'000);
}

static void test_threads() {
  Board board;
  constexpr uint32_t kPerThread = 200;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> done{0};
  // The "hardware": completes whatever runs, raising the line; the thread half runs in its own thread.
  std::thread hardware([&] {
    while (!stop.load()) {
      for (uint32_t slot = 0; slot < 2; ++slot) (void)board.gpu.complete(slot, (done.load() % 17) == 3 ? r::kExceptionJobReadFault : 0x01);
      std::this_thread::yield();
    }
  });
  std::thread half([&] {
    while (!stop.load()) {
      if (board.jobs.top_half()) board.jobs.bottom_half();
      (void)board.jobs.tick();
      std::this_thread::yield();
    }
  });
  auto submitter = [&](ChainKind kind, uint32_t context) {
    for (uint32_t n = 0; n < kPerThread; ++n) {
      Submission s;
      ChainRequest q = board.request(kind, 0x100000 + 64 * n, context);
      JobStatus st;
      while ((st = board.jobs.submit(q, &s)) == JobStatus::kQueueFull) std::this_thread::yield();
      CHECK(st == JobStatus::kOk);
      FenceStatus f;
      while ((f = board.jobs.wait(s, 1000)) == FenceStatus::TimedOut) {}
      ++done;
    }
  };
  std::thread a(submitter, ChainKind::kFragment, 1), b(submitter, ChainKind::kVertexTiler, 2), c(submitter, ChainKind::kFragment, 3);
  a.join();
  b.join();
  c.join();
  stop = true;
  hardware.join();
  half.join();
  CHECK(done.load() == 3 * kPerThread && board.jobs.idle() && board.binder.held() == 0);
  CHECK(board.recorder.size() == 3 * kPerThread);
  // Fences of each slot were signalled in order.
  uint64_t last[3] = {};
  bool ordered = true;
  for (const ChainCompletion& c2 : board.recorder.all) {
    ordered &= c2.fence > last[c2.slot];
    last[c2.slot] = c2.fence;
  }
  CHECK(ordered);
  CHECK(no_violations(board.gpu));
}

static void test_gpu_interrupt() {
  FakeDriverTime time;
  DmaArena memory;
  FakeMaliMidgardGpu gpu(time, &memory);
  MaliMidgardGpuInterrupt irq(gpu.regs, time);
  gpu.regs.write32(r::kGpuIrqMask, 0x00030081);
  CHECK(!irq.top_half());   // powered off: not ours
  irq.set_powered(true);
  CHECK(!irq.top_half());   // nothing pending
  CHECK(irq.bottom_half(nullptr) == 0);
  // A GPU fault: recorded, then GPU interrupts stay masked until the next reset.
  gpu.regs.poke(r::kGpuFaultStatus, 0x00030058);
  gpu.regs.poke(r::kGpuFaultAddressLo, 0x1234);
  gpu.regs.poke(r::kGpuFaultAddressHi, 0x1);
  gpu.regs.poke_bits(r::kGpuIrqRawstat, r::kGpuIrqGpuFault | r::kGpuIrqMultipleGpuFaults);
  CHECK(irq.top_half() && gpu.regs.peek(r::kGpuIrqMask) == 0);
  CHECK(irq.bottom_half(nullptr) == (r::kGpuIrqGpuFault | r::kGpuIrqMultipleGpuFaults));
  GpuFault fault;
  CHECK(irq.last_fault(&fault) && fault.exception() == 0x58 && fault.address == 0x100001234ull && fault.multiple);
  CHECK(gpu.regs.peek(r::kGpuIrqMask) == 0 && gpu.regs.peek(r::kGpuIrqRawstat) == 0 && irq.faults_masked() && irq.fault_count() == 1);
  irq.rearm();
  gpu.regs.write32(r::kGpuIrqMask, 0x00030081);
  // A stray clean completion is handed to the (idle) counters and cleared; the mask comes back.
  MaliMidgardPerfCounters counters(gpu.regs, time);
  gpu.regs.poke_bits(r::kGpuIrqRawstat, r::kGpuIrqCleanCachesCompleted);
  CHECK(irq.top_half() && irq.bottom_half(&counters) == r::kGpuIrqCleanCachesCompleted);
  CHECK(gpu.regs.peek(r::kGpuIrqMask) == 0x00030081 && gpu.regs.peek(r::kGpuIrqRawstat) == 0);
  // The clean for the job errata: CLEAN_INV_CACHES and its completion (polled).
  CHECK(irq.clean_invalidate_caches() && irq.cleans() == 1 && gpu.cleans() == 1);
  CHECK(gpu.regs.writes_to(r::kGpuCommand).back() == r::kGpuCommandCleanInvCaches && (gpu.regs.peek(r::kGpuIrqRawstat) & r::kGpuIrqCleanCachesCompleted) == 0);
  gpu.clean_works = false;
  const uint64_t before = time.now_us();
  CHECK(!irq.clean_invalidate_caches() && time.now_us() - before >= MaliMidgardGpuInterrupt::kCleanLimitUs);
  gpu.clean_works = true;
  // A counter sample under the cache lock completes through its own poll.
  Identity id;
  CHECK(identify(0x08602000, &id));
  counters.enable(id, 0);
  CHECK(irq.sample_counters(counters, 0) == PerfStatus::kBadAddress);
  irq.set_powered(false);
  CHECK(irq.bottom_half(nullptr) == 0);
  CHECK(!irq.last_fault(nullptr));
}

int main() {
  test_submission_v5();
  test_submission_v4();
  test_failures();
  test_soft_stop_resume();
  test_kill_context();
  test_t600_stop_errata();
  test_tile_range_errata();
  test_cache_errata();
  test_reset_errata_t760();
  test_10883();
  test_watchdog_reset();
  test_affinity();
  test_refusals();
  test_busy_time();
  test_threads();
  test_gpu_interrupt();
  if (g_failed) {
    printf("MaliMidgardJobManagerTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("MaliMidgardJobManagerTest: all passed\n");
  return 0;
}
