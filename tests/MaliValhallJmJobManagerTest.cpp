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

// Host test of the job chains and the job manager of the Mali Valhall JM driver (MaliValhallJmChain.*, MaliValhallJmJobManager.*,
// docs/Hardware/Arm/MaliValhallJm.md section 10) against the device model in tests/FakeMaliValhallJmGpu.hpp, which walks the chains through the
// page tables the driver built: the chain layout and its validator (every truncation and every bit flip), the exact NEXT-register sequence, chains
// that run end to end and write memory, two chains on the hardware and merged completions, failures with the queued chain parked and restarted,
// the TTRX_3076 reset, the 500 ms timeout with soft stop, reset and resubmission from JS_TAIL, a reset that fails, context teardown with NOP and
// HARD_STOP_0/1, JS_FEATURES, a full queue, address spaces running out, polling without an interrupt line, and several threads at once.
//
// Built twice: with tests/HostThreads.cpp (a real DeferredWork thread and the thread cases), and with tests/KernelStubs.cpp plus
// src/Kernel/Sync.cpp and -DMALI_JM_NO_THREADS (no thread can start: everything runs from wait() and poll()).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <vector>
#ifndef MALI_JM_NO_THREADS
#include <thread>
#endif
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliValhallJmGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakeMaliValhallJmGpu;
using hardware::driver::DmaBuffer;
using hardware::driver::FenceStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = uint64_t{1} << 20;
constexpr uint32_t kJobLine = 33;

uint32_t le32(ConstByteView v, uint64_t offset) {
  return uint32_t{v[offset]} | uint32_t{v[offset + 1]} << 8 | uint32_t{v[offset + 2]} << 16 | uint32_t{v[offset + 3]} << 24;
}
uint64_t le64(ConstByteView v, uint64_t offset) { return le32(v, offset) | uint64_t{le32(v, offset + 4)} << 32; }

struct Hooks final : IJobManagerHooks {
  MaliValhallJmGpuControl* control = nullptr;
  MaliValhallJmMmu* mmu = nullptr;
  MaliValhallJmJobManager* jobs = nullptr;
  std::atomic<int> resets{0}, cycle_gets{0}, cycle_puts{0};
  bool fail = false;
  bool full_reset() override {
    ++resets;
    if (fail) return false;
    if (control->soft_reset() == ResetResult::Timeout) return false;
    mmu->reset();
    jobs->reset_interrupts();
    return true;
  }
  void cycle_counter_get() override { ++cycle_gets; }
  void cycle_counter_put() override { ++cycle_puts; }
  // 15.7 reduced to what the job manager relies on: the command (the device's power and counter steps have their own test) and a reset to leave.
  std::atomic<int> enters{0}, exits{0};
  bool refuse_protected = false, fail_exit = false;
  bool enter_protected_mode() override {
    ++enters;
    if (refuse_protected) return false;
    control->registers().write32(reg::kGpuCommand, reg::kGpuCommandSetProtectedMode);
    return true;
  }
  bool exit_protected_mode() override {
    ++exits;
    if (fail_exit) return false;
    if (control->soft_reset() == ResetResult::Timeout) return false;
    mmu->reset();
    jobs->reset_interrupts();
    return true;
  }
};

struct Options {
  uint32_t as_present = 0xFF;
  bool bus_fault_reset = false;
  bool interrupts = true;
};

struct Rig {
  DmaArena arena{64 * MiB};
  FakeMaliValhallJmGpu gpu;
  FakeDriverTime time;
  MaliValhallJmGpuControl control;
  MaliValhallJmMmu mmu;
  Hooks hooks;
  MaliValhallJmJobManager jobs;
  FakeInterruptLines lines;
  explicit Rig(const Options& options = Options())
      : gpu(config(options), nullptr, &arena), control(gpu.registers(), time), mmu(gpu.registers(), time, mmu_settings(options)),
        jobs(gpu.registers(), time, mmu, job_settings(gpu.config(), options), hooks) {
    hooks.control = &control;
    hooks.mmu = &mmu;
    hooks.jobs = &jobs;
    mmu.set_powered(true);
    mmu.reset();
    jobs.set_powered(true);
    jobs.reset_interrupts();
    lines.refuse_attach = !options.interrupts;
    const bool attached = lines.attach(kJobLine, true, true, &MaliValhallJmJobManager::interrupt_routine, &jobs, "job");
    jobs.set_interrupts_attached(attached);
    gpu.on_job_interrupt = [this] { lines.raise(kJobLine); };
  }
  ~Rig() { lines.detach(kJobLine, &MaliValhallJmJobManager::interrupt_routine, &jobs); }
  static FakeMaliValhallJmGpu::Config config(const Options& options) {
    FakeMaliValhallJmGpu::Config c;
    c.as_present = options.as_present;
    return c;
  }
  static MmuSettings mmu_settings(const Options& options) {
    MmuSettings s;
    s.as_present = options.as_present;
    return s;
  }
  static JobManagerSettings job_settings(const FakeMaliValhallJmGpu::Config& c, const Options& options) {
    JobManagerSettings s;
    s.js_present = c.js_present;
    for (uint32_t n = 0; n < kMaxJobSlots; ++n) s.js_features[n] = c.js_features[n];
    s.shader_present = c.shader_present;
    s.reset_after_bus_fault = options.bus_fault_reset;
    return s;
  }
};

// One GPU context: a VM with a job buffer and a data buffer mapped.
struct Context {
  MaliValhallJmVm vm;
  DmaBuffer job_memory, data;
  uint64_t jobs_va = 0, data_va = 0;
  Context(Rig& rig) : vm(rig.arena, rig.mmu) {
    if (!vm.initialize()) abort();
    if (!job_memory.allocate(rig.arena, 64 * 1024) || !data.allocate(rig.arena, 4096)) abort();
    if (vm.map(job_memory.bus(), job_memory.size(), kMapRead | kMapWrite, &jobs_va) != MapError::None) abort();
    if (vm.map(data.bus(), data.size(), kMapRead | kMapWrite, &data_va) != MapError::None) abort();
  }
  // A chain of `count` write value jobs at `offset` in the job buffer: job i writes `base + i` to data word i.
  MaliValhallJmChainBuilder writes(uint64_t offset, uint32_t count, uint32_t base) {
    MaliValhallJmChainBuilder chain(job_memory.view().subview(offset), jobs_va + offset);
    for (uint32_t i = 0; i < count; ++i) {
      if (chain.add_write_value(data_va + 4 * i, desc::WriteValueType::kImmediate32, base + i) != ChainError::None) abort();
    }
    job_memory.clean();
    return chain;
  }
  ChainSubmission submission(const MaliValhallJmChainBuilder& chain, uint32_t slot = 1) {
    ChainSubmission s;
    s.slot = slot;
    s.first_job = chain.first();
    s.vm = &vm;
    s.memory = ConstByteView(job_memory.view());
    s.memory_gpu_address = jobs_va;
    return s;
  }
  uint32_t word(uint32_t i) const { return le32(ConstByteView(data.view()), 4 * i); }
};

// --- The chain layout and the validator

void test_chain_layout() {
  uint8_t storage[4096] = {};
  ByteView memory(storage);
  MaliValhallJmChainBuilder chain(memory, 0x10000);
  CHECK(chain.first() == 0);
  CHECK(chain.add_write_value(0x20008, desc::WriteValueType::kImmediate64, 0x1122334455667788ULL) == ChainError::None);
  CHECK(chain.add_null() == ChainError::None);
  CacheFlushJob flush;
  flush.l2_clean = flush.l2_invalidate = flush.job_manager_clean = true;
  JobOptions barrier;
  barrier.barrier = true;
  barrier.dependency1 = 1;
  CHECK(chain.add_cache_flush(flush, barrier) == ChainError::None);
  CHECK(chain.first() == 0x10000);
  CHECK(chain.job_count() == 3 && chain.last_index() == 3);
  CHECK(chain.job_types() == ((1u << 2) | (1u << 1) | (1u << 3)));
  // Job 1 at 0: word 4 = type 2 << 1 | index 1 << 16; word 5 = 0; Next = 0x10080. Payload: address, type 7, immediate.
  ConstByteView v(memory);
  CHECK(le32(v, 0) == 0 && le32(v, 4) == 0 && le64(v, 8) == 0);
  CHECK(le32(v, 16) == ((2u << 1) | (1u << 16)));
  CHECK(le32(v, 20) == 0);
  CHECK(le64(v, 24) == 0x10080);
  CHECK(le64(v, 32) == 0x20008 && le32(v, 40) == 7 && le64(v, 48) == 0x1122334455667788ULL);
  // Job 2 (null) at 128, job 3 (cache flush) at 256 with the barrier (bit 8) and Dependency 1 = 1.
  CHECK(le32(v, 128 + 16) == ((1u << 1) | (2u << 16)) && le64(v, 128 + 24) == 0x10100);
  CHECK(le32(v, 256 + 16) == ((3u << 1) | (1u << 8) | (3u << 16)) && le32(v, 256 + 20) == 1);
  CHECK(le64(v, 256 + 24) == 0);
  CHECK(le32(v, 256 + 32) == ((1u << 16)) && le32(v, 256 + 36) == 3);   // job manager clean (16); L2 clean and invalidate (32, 33)
  ChainSummary summary;
  CHECK(check_chain(v, 0x10000, 0x10000, &summary) == ChainCheck::Ok);
  CHECK(summary.jobs == 3 && summary.types == chain.job_types());
  CHECK(chain.bytes_used() == 256 + 40);

  // Tiling jobs depend on the previous tiling job through Dependency 2.
  MaliValhallJmChainBuilder tiling(memory, 0x10000);
  ByteView payload;
  uint64_t address = 0;
  CHECK(tiling.add(desc::JobType::kMallocVertex, 352, JobOptions(), &payload, &address) == ChainError::None);
  CHECK(address == 0x10000 && payload.size() == 352);
  CHECK(tiling.add(desc::JobType::kCompute, 96, JobOptions(), nullptr, nullptr) == ChainError::None);
  CHECK(tiling.add(desc::JobType::kMallocVertex, 352, JobOptions(), nullptr, &address) == ChainError::None);
  CHECK(address == 0x10000 + 384 + 128);
  CHECK(le32(v, 384 + 128 + 20) == (1u << 16));   // Dependency 2 = job 1
  CHECK(le32(v, 384 + 20) == 0);                 // the compute job has none
  CHECK(check_chain(v, 0x10000, 0x10000, nullptr) == ChainCheck::Ok);
  // Removing the tiling dependency breaks the rule.
  storage[384 + 128 + 22] = 0;
  CHECK(check_chain(v, 0x10000, 0x10000, nullptr) == ChainCheck::BadDependency);

  // Refusals change nothing.
  MaliValhallJmChainBuilder small(memory.first(200), 0x10000);
  CHECK(small.add_null() == ChainError::None);
  CHECK(small.add_null() == ChainError::None);      // [128, 160) fits in 200 bytes
  CHECK(small.add_null() == ChainError::NoSpace);   // [256, 288) does not
  CHECK(small.job_count() == 2);
  MaliValhallJmChainBuilder tiny(memory.first(31), 0x10000);
  CHECK(tiny.add_null() == ChainError::NoSpace && tiny.first() == 0);
  MaliValhallJmChainBuilder misaligned(memory, 0x10040);
  CHECK(misaligned.add_null() == ChainError::NotReady);
  MaliValhallJmChainBuilder bad(memory, 0x10000);
  CHECK(bad.add(5, 0, JobOptions(), nullptr, nullptr) == ChainError::BadArguments);   // vertex: not a v9 type
  CHECK(bad.add(13, 0, JobOptions(), nullptr, nullptr) == ChainError::BadArguments);
  JobOptions forward;
  forward.dependency1 = 1;
  CHECK(bad.add_null(forward) == ChainError::BadArguments);   // job 1 cannot depend on job 1
  CHECK(bad.add_write_value(0x20002, desc::WriteValueType::kImmediate32, 1) == ChainError::BadArguments);   // misaligned
  CHECK(bad.add_write_value(0x20000, desc::WriteValueType::kImmediate8, 0x100) == ChainError::BadArguments);  // does not fit 8 bits
  CHECK(bad.add_write_value(0x20000, 0, 0) == ChainError::BadArguments);
  CHECK(bad.add_write_value(0x20000, 8, 0) == ChainError::BadArguments);
  CHECK(bad.add_write_value(0, desc::WriteValueType::kZero, 0) == ChainError::BadArguments);
  CHECK(bad.job_count() == 0);
  CHECK(strcmp(chain_error_name(ChainError::NoSpace), "no space left in the chain buffer") == 0);

  // JS_FEATURES bits.
  CHECK(js_feature_bit(desc::JobType::kFragment) == (1u << 9));
  CHECK(js_feature_bit(desc::JobType::kMallocVertex) == (1u << 7));
  CHECK(js_feature_bit(desc::JobType::kNotStarted) == 0);
  CHECK(js_features_needed((1u << 11) | (1u << 4)) == ((1u << 7) | (1u << 4)));
  CHECK(slot_for_job_types(1u << 9) == 0 && slot_for_job_types(1u << 4) == 1);
}

void test_chain_too_many_jobs() {
  std::vector<uint8_t> storage(uint64_t{kMaxChainJobs + 1} * 128);
  ByteView memory(storage.data(), storage.size());
  MaliValhallJmChainBuilder chain(memory, 0x100000);
  for (uint32_t i = 0; i < kMaxChainJobs; ++i) {
    if (chain.add_null() != ChainError::None) { CHECK(false); break; }
  }
  CHECK(chain.add_null() == ChainError::TooManyJobs);
  ChainSummary summary;
  CHECK(check_chain(ConstByteView(memory), 0x100000, 0x100000, &summary) == ChainCheck::Ok);
  CHECK(summary.jobs == kMaxChainJobs);
}

void test_chain_validator_truncation_and_bit_flips() {
  uint8_t storage[1024] = {};
  ByteView memory(storage);
  MaliValhallJmChainBuilder chain(memory, 0x40000);
  CHECK(chain.add_write_value(0x50000, desc::WriteValueType::kImmediate32, 5) == ChainError::None);
  JobOptions dep;
  dep.dependency1 = 1;
  CHECK(chain.add_null(dep) == ChainError::None);
  CHECK(chain.add(desc::JobType::kTiler, 64, JobOptions(), nullptr, nullptr) == ChainError::None);
  CHECK(chain.add(desc::JobType::kFullscreen, 64, JobOptions(), nullptr, nullptr) == ChainError::None);
  const uint64_t used = chain.bytes_used();
  CHECK(check_chain(ConstByteView(memory).first(used), 0x40000, 0x40000, nullptr) == ChainCheck::Ok);
  // Every truncation: the last record's header must lie inside.
  const uint64_t last_header_end = 3 * 128 + 32;
  for (uint64_t size = 0; size < used; ++size) {
    const ChainCheck check = check_chain(ConstByteView(memory).first(size), 0x40000, 0x40000, nullptr);
    if (size < last_header_end) CHECK(check == ChainCheck::OutsideMemory);
    else CHECK(check == ChainCheck::Ok);
  }
  // Every single-bit flip of the used bytes: never a crash; flips in a header word the validator checks are refused.
  uint32_t refused = 0, accepted = 0;
  for (uint64_t byte = 0; byte < used; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      storage[byte] ^= static_cast<uint8_t>(1u << bit);
      ChainSummary summary;
      const ChainCheck check = check_chain(ConstByteView(memory).first(used), 0x40000, 0x40000, &summary);
      storage[byte] ^= static_cast<uint8_t>(1u << bit);
      const uint64_t in_record = byte % 128;
      const bool header = in_record < 32;
      // Always refused: a GPU-written word not zero (bytes 0..15), another index (18, 19), another Next (24..31: misaligned, outside, or a
      // record whose index is wrong). A flip of the type (byte 16) or of a dependency (20..23) may give another valid chain (a known type, an
      // earlier job): it is accepted only if it still obeys the rules, which the validator itself decides; the payloads are not checked.
      const bool must_refuse = header && (in_record < 16 || in_record == 18 || in_record == 19 || in_record >= 24);
      if (must_refuse) CHECK(check != ChainCheck::Ok);
      refused += check != ChainCheck::Ok;
      accepted += check == ChainCheck::Ok;
    }
  }
  CHECK(refused > 0 && accepted > 0);
  CHECK(check_chain(ConstByteView(memory), 0x40000, 0, nullptr) == ChainCheck::Empty);
  CHECK(check_chain(ConstByteView(memory), 0x40000, 0x40040, nullptr) == ChainCheck::Misaligned);
  CHECK(check_chain(ConstByteView(memory), 0x40080, 0x40000, nullptr) == ChainCheck::OutsideMemory);
  // A loop back to the first job: the index check ends it.
  ConstByteView v(memory);
  const uint64_t saved = le64(v, 3 * 128 + 24);
  CHECK(pack::put_u64(memory, 3 * 128 + 24, 0x40000));
  CHECK(check_chain(v, 0x40000, 0x40000, nullptr) == ChainCheck::BadIndex);
  CHECK(pack::put_u64(memory, 3 * 128 + 24, saved));
  CHECK(strcmp(chain_check_name(ChainCheck::NotClean), "GPU-written job words not zero") == 0);
}

// --- Submission and completion

void test_submit_sequence_and_completion() {
  Rig rig;
  Context ctx(rig);
  MaliValhallJmChainBuilder chain = ctx.writes(0, 3, 100);
  rig.gpu.registers().clear_log();
  uint64_t fence = 0;
  CHECK(rig.jobs.submit(ctx.submission(chain), &fence) == SubmitError::None);
  CHECK(fence == 1);
  const Optional<uint32_t> as = rig.mmu.address_space_of(ctx.vm);
  CHECK(as.has_value());
  const uint32_t base = reg::job_slot(1);
  const uint32_t config = *as | (8u << 16) | (3u << 8) | (3u << 12) | (1u << 14);   // flag 0 for the first chain
  CHECK(rig.gpu.registers().wrote_in_order({{base + reg::kJsHeadNext, static_cast<uint32_t>(chain.first())},
                                            {base + reg::kJsHeadNext + 4, chain.first() >> 32},
                                            {base + reg::kJsAffinityNext, 0x1F},
                                            {base + reg::kJsAffinityNext + 4, 0},
                                            {base + reg::kJsConfigNext, config},
                                            {base + reg::kJsFlushIdNext, 0},
                                            {base + reg::kJsCommandNext, 1}}));
  CHECK(rig.jobs.wait(1, fence, 1'000'000) == FenceStatus::Done);
  CHECK(ctx.word(0) == 100 && ctx.word(1) == 101 && ctx.word(2) == 102);
  CHECK(le32(ConstByteView(ctx.job_memory.view()), 0) == 1);   // the GPU wrote DONE into each header
  CHECK(rig.jobs.idle() && rig.jobs.on_hardware(1) == 0);
  CHECK(rig.mmu.users(*as) == 0);                               // the AS was released
  CHECK(rig.gpu.registers().peek(reg::kJobIrqMask) == 0x00070007);
  // The second chain on the slot carries JOB_CHAIN_FLAG 1.
  MaliValhallJmChainBuilder second = ctx.writes(4096, 1, 7);
  CHECK(rig.jobs.submit(ctx.submission(second), &fence) == SubmitError::None);
  CHECK(rig.jobs.wait(1, fence, 1'000'000) == FenceStatus::Done);
  const auto started = rig.gpu.started_chains();
  CHECK(started.size() == 2 && started[0].config == config && started[1].config == (config | (1u << 11)));
  CHECK(started[1].affinity == 0x1F);
  CHECK(rig.gpu.violations().empty());
}

void test_two_chains_and_merged_completion() {
  Rig rig;
  Context ctx(rig);
  rig.gpu.hold_jobs = true;
  MaliValhallJmChainBuilder a = ctx.writes(0, 1, 1), b = ctx.writes(4096, 1, 2), c = ctx.writes(8192, 1, 3);
  uint64_t fa = 0, fb = 0, fc = 0;
  CHECK(rig.jobs.submit(ctx.submission(a), &fa) == SubmitError::None);
  CHECK(rig.jobs.submit(ctx.submission(b), &fb) == SubmitError::None);
  CHECK(rig.jobs.submit(ctx.submission(c), &fc) == SubmitError::None);
  CHECK(rig.jobs.on_hardware(1) == 2 && rig.jobs.queued(1) == 3);   // two on the hardware, one waiting in the ring
  rig.gpu.run_slot(1);                                               // a ends, b starts (held)
  rig.jobs.poll();
  CHECK(rig.jobs.timeline(1).finished(fa) && !rig.jobs.timeline(1).finished(fb));
  CHECK(rig.jobs.on_hardware(1) == 2);                               // c went into NEXT
  // b and c end together: one done bit, JS_STATE empty: both counted.
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(1);
  CHECK(rig.jobs.wait(1, fc, 1'000'000) == FenceStatus::Done);
  CHECK(rig.jobs.wait(1, fb, 0) == FenceStatus::Done);
  CHECK(ctx.word(0) == 3);
  CHECK(rig.jobs.idle());
  CHECK(rig.gpu.violations().empty());
}

void test_failure_parks_and_restarts_queued_chain() {
  Rig rig;
  Context ctx(rig);
  rig.gpu.hold_jobs = true;
  MaliValhallJmChainBuilder a = ctx.writes(0, 2, 10), b = ctx.writes(4096, 1, 20);
  rig.gpu.fail_at.push_back({a.first() + 128, 0x58});   // DATA_INVALID_FAULT in a's second job
  uint64_t fa = 0, fb = 0;
  CHECK(rig.jobs.submit(ctx.submission(a), &fa) == SubmitError::None);
  CHECK(rig.jobs.submit(ctx.submission(b), &fb) == SubmitError::None);
  rig.gpu.registers().clear_log();
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(1);
  CHECK(rig.jobs.wait(1, fa, 1'000'000) == FenceStatus::Failed);
  CHECK(rig.jobs.wait(1, fb, 1'000'000) == FenceStatus::Done);
  const ChainFailure failure = rig.jobs.last_failure();
  CHECK(failure.valid && failure.status == 0x58 && failure.fence == fa && failure.head == a.first() && failure.slot == 1);
  const uint32_t base = reg::job_slot(1);
  CHECK(rig.gpu.registers().wrote_in_order({{base + reg::kJsCommandNext, 0}, {reg::kJobIrqClear, 1u << 17}, {base + reg::kJsCommandNext, 1}}));
  CHECK(ctx.word(0) == 20);                                           // b ran after the failure
  const ConstByteView jobs(ctx.job_memory.view());
  CHECK(le32(jobs, 128) == 0x58 && le64(jobs, 128 + 8) == a.first() + 128);   // the GPU wrote the fault into the header
  CHECK(rig.hooks.resets == 0);                                       // DATA_INVALID needs no reset
  CHECK(rig.gpu.violations().empty());
}

void test_job_bus_fault_reset() {
  for (bool erratum : {false, true}) {
    Options options;
    options.bus_fault_reset = erratum;
    Rig rig(options);
    Context ctx(rig);
    MaliValhallJmChainBuilder a = ctx.writes(0, 1, 1);
    rig.gpu.fail_at.push_back({a.first(), kJsStatusJobBusFault});
    uint64_t fa = 0, fb = 0;
    CHECK(rig.jobs.submit(ctx.submission(a), &fa) == SubmitError::None);
    CHECK(rig.jobs.wait(1, fa, 1'000'000) == FenceStatus::Failed);
    CHECK(rig.hooks.resets == (erratum ? 1 : 0));
    CHECK(rig.jobs.resets() == (erratum ? 1u : 0u));
    // The GPU works after the reset.
    MaliValhallJmChainBuilder b = ctx.writes(4096, 1, 9);
    CHECK(rig.jobs.submit(ctx.submission(b), &fb) == SubmitError::None);
    CHECK(rig.jobs.wait(1, fb, 1'000'000) == FenceStatus::Done);
    CHECK(ctx.word(0) == 9);
    CHECK(rig.gpu.violations().empty());
  }
}

void test_translation_fault_fails_chain() {
  Rig rig;
  Context ctx(rig);
  MaliValhallJmChainBuilder chain(ctx.job_memory.view(), ctx.jobs_va);
  CHECK(chain.add_write_value(uint64_t{0x7F} << 32, desc::WriteValueType::kImmediate32, 1) == ChainError::None);   // not mapped
  uint64_t fence = 0;
  CHECK(rig.jobs.submit(ctx.submission(chain), &fence) == SubmitError::None);
  CHECK(rig.jobs.wait(1, fence, 1'000'000) == FenceStatus::Failed);
  CHECK((rig.jobs.last_failure().status & 0xF8) == 0xC0);   // TRANSLATION_FAULT at some level
  rig.mmu.process_faults();                                 // the MMU side: a real fault, reported
  CHECK(rig.mmu.fault_count() == 1);
}

void test_timeout_soft_stop_reset_and_resume() {
  for (bool transient : {true, false}) {
    Rig rig;
    Context ctx(rig);
    rig.gpu.reset_clears_hangs = transient;
    MaliValhallJmChainBuilder chain = ctx.writes(0, 3, 40);
    const uint64_t hung = chain.first() + 128;
    rig.gpu.hang_at.push_back(hung);
    uint64_t fence = 0;
    CHECK(rig.jobs.submit(ctx.submission(chain), &fence) == SubmitError::None);
    rig.gpu.registers().clear_log();
    const FenceStatus status = rig.jobs.wait(1, fence, 3'000'000);
    const uint32_t base = reg::job_slot(1);
    CHECK(rig.gpu.registers().wrote_in_order({{reg::kJobIrqMask, 0}, {base + reg::kJsCommandNext, 0}, {base + reg::kJsCommand, 2}}));
    CHECK(rig.gpu.stops(false) >= 1);
    if (transient) {
      CHECK(status == FenceStatus::Done);
      CHECK(rig.hooks.resets == 1 && rig.jobs.resets() == 1 && rig.jobs.timeouts() == 1);
      CHECK(ctx.word(0) == 40 && ctx.word(1) == 41 && ctx.word(2) == 42);
      // Resubmitted from JS_TAIL: the first job ran once, the chain restarted at the hung job.
      uint32_t first_runs = 0;
      for (const auto& job : rig.gpu.jobs_run()) first_runs += job.address == chain.first();
      CHECK(first_runs == 1);
      const auto started = rig.gpu.started_chains();
      CHECK(started.size() == 2 && started.back().head == hung);
    } else {
      CHECK(status == FenceStatus::Failed);
      CHECK(rig.hooks.resets == 2 && rig.jobs.timeouts() == 2);
      CHECK(rig.jobs.last_failure().status == kJsStatusStopped);
      CHECK(rig.jobs.idle());
    }
    CHECK(rig.time.now_us() >= kJobTimeoutUs);
    CHECK(rig.gpu.violations().empty());
  }
}

void test_reset_failure_loses_device() {
  Rig rig;
  Context ctx(rig);
  rig.hooks.fail = true;
  rig.gpu.hold_jobs = true;
  MaliValhallJmChainBuilder a = ctx.writes(0, 1, 1), b = ctx.writes(4096, 1, 2), c = ctx.writes(8192, 1, 3);
  rig.gpu.hang_at.push_back(a.first());
  uint64_t fa = 0, fb = 0, fc = 0;
  CHECK(rig.jobs.submit(ctx.submission(a), &fa) == SubmitError::None);
  CHECK(rig.jobs.submit(ctx.submission(b), &fb) == SubmitError::None);
  CHECK(rig.jobs.submit(ctx.submission(c), &fc) == SubmitError::None);
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(1);   // a hangs
  CHECK(rig.jobs.wait(1, fa, 2'000'000) == FenceStatus::Failed);
  CHECK(rig.jobs.device_lost());
  CHECK(rig.jobs.wait(1, fb, 0) == FenceStatus::Failed && rig.jobs.wait(1, fc, 0) == FenceStatus::Failed);
  uint64_t fd = 0;
  CHECK(rig.jobs.submit(ctx.submission(a), &fd) == SubmitError::DeviceLost);
  CHECK(rig.gpu.registers().peek(reg::kJobIrqMask) == 0);
  CHECK(rig.jobs.idle());
}

void test_cancel_context() {
  Rig rig;
  Context a(rig), b(rig);
  rig.gpu.hold_jobs = true;
  MaliValhallJmChainBuilder ca = a.writes(0, 1, 1), cb = b.writes(0, 1, 2), cb2 = b.writes(4096, 1, 3);
  uint64_t fa = 0, fb = 0, fb2 = 0;
  CHECK(rig.jobs.submit(a.submission(ca), &fa) == SubmitError::None);    // running
  CHECK(rig.jobs.submit(b.submission(cb), &fb) == SubmitError::None);    // in NEXT
  CHECK(rig.jobs.submit(b.submission(cb2), &fb2) == SubmitError::None);  // in the ring
  rig.gpu.registers().clear_log();
  CHECK(rig.jobs.cancel_context(b.vm, 1'000'000));
  const uint32_t base = reg::job_slot(1);
  CHECK(rig.gpu.registers().writes_to(base + reg::kJsCommandNext).size() == 1 && rig.gpu.registers().writes_to(base + reg::kJsCommandNext)[0] == 0);
  CHECK(rig.gpu.registers().writes_to(base + reg::kJsCommand).empty());   // a's chain was not touched
  CHECK(rig.jobs.wait(1, fb, 0) == FenceStatus::TimedOut);                // (signalled in order: after a)
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(1);
  CHECK(rig.jobs.wait(1, fa, 1'000'000) == FenceStatus::Done);
  CHECK(rig.jobs.wait(1, fb, 0) == FenceStatus::Failed && rig.jobs.wait(1, fb2, 0) == FenceStatus::Failed);
  CHECK(rig.jobs.last_failure().status == kJsStatusTerminated);
  CHECK(b.word(0) == 0);

  // A running chain is hard-stopped by its own chain flag (the third chain on the slot: flag 0 again after a (0) and b (1)).
  rig.gpu.hold_jobs = true;
  MaliValhallJmChainBuilder ca2 = a.writes(8192, 1, 5);
  uint64_t fa2 = 0;
  CHECK(rig.jobs.submit(a.submission(ca2), &fa2) == SubmitError::None);
  const uint32_t flag = (rig.gpu.started_chains().back().config >> 11) & 1;
  rig.gpu.registers().clear_log();
  CHECK(rig.jobs.cancel_context(a.vm, 1'000'000));
  CHECK(rig.gpu.registers().writes_to(base + reg::kJsCommand).size() == 1);
  CHECK(rig.gpu.registers().writes_to(base + reg::kJsCommand)[0] == (flag ? reg::kJsCommandHardStop1 : reg::kJsCommandHardStop0));
  CHECK(rig.jobs.wait(1, fa2, 0) == FenceStatus::Failed);
  CHECK(rig.gpu.stops(true) == 1);
  CHECK(rig.jobs.idle());
  CHECK(rig.gpu.violations().empty());
}

void test_refusals() {
  Rig rig;
  Context ctx(rig);
  uint64_t fence = 0;
  MaliValhallJmChainBuilder chain = ctx.writes(0, 1, 1);
  ChainSubmission s = ctx.submission(chain);
  CHECK(rig.jobs.submit(s, nullptr) == SubmitError::BadArguments);
  s.slot = 3;
  CHECK(rig.jobs.submit(s, &fence) == SubmitError::BadArguments);
  s = ctx.submission(chain);
  s.first_job += 64;
  CHECK(rig.jobs.submit(s, &fence) == SubmitError::BadArguments);
  s = ctx.submission(chain);
  s.vm = nullptr;
  CHECK(rig.jobs.submit(s, &fence) == SubmitError::BadArguments);
  // The validator: a GPU-written word left over.
  ctx.job_memory.view()[0] = 1;
  CHECK(rig.jobs.submit(ctx.submission(chain), &fence) == SubmitError::BadChain);
  CHECK(rig.jobs.chain_check() == ChainCheck::NotClean);
  ctx.job_memory.view()[0] = 0;
  // JS_FEATURES: slot 1 (0x1FE) takes no fragment job; slot 0 (0x20E) does; slot 2 (0x7E) takes no tiling job.
  MaliValhallJmChainBuilder fragment(ctx.job_memory.view().subview(8192), ctx.jobs_va + 8192);
  CHECK(fragment.add(desc::JobType::kFragment, 32, JobOptions(), nullptr, nullptr) == ChainError::None);
  ChainSubmission f = ctx.submission(fragment, 1);
  CHECK(rig.jobs.submit(f, &fence) == SubmitError::SlotRefuses);
  ChainSubmission described = ctx.submission(fragment, 2);
  described.memory = ConstByteView();
  described.job_types = 1u << desc::JobType::kMallocVertex;
  CHECK(rig.jobs.submit(described, &fence) == SubmitError::SlotRefuses);
  CHECK(rig.jobs.idle());
  // A full queue.
  rig.gpu.hold_jobs = true;
  uint32_t accepted = 0;
  for (uint32_t i = 0; i < kSlotQueueDepth; ++i) accepted += rig.jobs.submit(ctx.submission(chain), &fence) == SubmitError::None;
  CHECK(accepted == kSlotQueueDepth);
  CHECK(rig.jobs.submit(ctx.submission(chain), &fence) == SubmitError::QueueFull);
  CHECK(rig.jobs.submit(ctx.submission(chain, 2), &fence) == SubmitError::None);   // another slot has its own ring
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(1);
  rig.gpu.run_slot(2);
  CHECK(rig.jobs.wait(1, rig.jobs.timeline(1).last_created(), 2'000'000) == FenceStatus::Done);
  CHECK(rig.jobs.wait(2, fence, 1'000'000) == FenceStatus::Done);
  CHECK(rig.jobs.wait(1, 999, 0) == FenceStatus::Failed);   // never handed out
  CHECK(strcmp(submit_error_name(SubmitError::SlotRefuses), "job slot does not take a job type of the chain") == 0);
  CHECK(rig.gpu.violations().empty());
}

void test_address_spaces_run_out() {
  Options options;
  options.as_present = 0x1;
  Rig rig(options);
  Context a(rig), b(rig);
  rig.gpu.hold_jobs = true;
  MaliValhallJmChainBuilder ca = a.writes(0, 1, 1), cb = b.writes(0, 1, 2);
  uint64_t fa = 0, fb = 0;
  CHECK(rig.jobs.submit(a.submission(ca), &fa) == SubmitError::None);
  CHECK(rig.jobs.submit(b.submission(cb, 2), &fb) == SubmitError::None);
  CHECK(rig.jobs.on_hardware(1) == 1 && rig.jobs.on_hardware(2) == 0);   // b waits for the only AS
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(1);
  CHECK(rig.jobs.wait(1, fa, 1'000'000) == FenceStatus::Done);
  CHECK(rig.jobs.wait(2, fb, 1'000'000) == FenceStatus::Done);           // it took the AS when a ended
  CHECK(b.word(0) == 2 && a.word(0) == 1);
  CHECK(rig.gpu.violations().empty());
}

void test_cycle_counter_requirement() {
  Rig rig;
  Context ctx(rig);
  MaliValhallJmChainBuilder chain = ctx.writes(0, 1, 1);
  ChainSubmission s = ctx.submission(chain);
  s.cycle_counter = true;
  uint64_t fence = 0;
  CHECK(rig.jobs.submit(s, &fence) == SubmitError::None);
  CHECK(rig.hooks.cycle_gets == 1);
  CHECK(rig.jobs.wait(1, fence, 1'000'000) == FenceStatus::Done);
  CHECK(rig.hooks.cycle_puts == 1);
}

void test_polling_without_interrupts() {
  Options options;
  options.interrupts = false;
  Rig rig(options);
  Context ctx(rig);
  hardware::driver::DeferredWork work;
  (void)work.start("mali-job", &MaliValhallJmJobManager::work_routine, &rig.jobs);
  rig.jobs.set_work(&work);
  for (uint32_t i = 0; i < 5; ++i) {
    MaliValhallJmChainBuilder chain = ctx.writes(4096 * i, 2, 10 * i);
    uint64_t fence = 0;
    CHECK(rig.jobs.submit(ctx.submission(chain, 1 + (i & 1)), &fence) == SubmitError::None);
    CHECK(rig.jobs.wait(1 + (i & 1), fence, 1'000'000) == FenceStatus::Done);
    CHECK(ctx.word(0) == 10 * i && ctx.word(1) == 10 * i + 1);
  }
  CHECK(rig.lines.unhandled(kJobLine) == 0);
  work.stop();
  rig.jobs.set_work(nullptr);
}

void test_interrupt_routine() {
  Rig rig;
  CHECK(!rig.jobs.handle_interrupt());   // status 0: not ours
  rig.gpu.registers().set_dead(true);
  CHECK(!rig.jobs.handle_interrupt());   // all-ones: no power
  rig.gpu.registers().set_dead(false);
  rig.jobs.set_powered(false);
  rig.gpu.registers().poke(reg::kJobIrqRawstat, 1);
  CHECK(!rig.jobs.handle_interrupt());   // suspended: the line is ignored
  rig.jobs.set_powered(true);
  CHECK(rig.jobs.handle_interrupt());
  CHECK(rig.gpu.registers().peek(reg::kJobIrqMask) == 0);
  rig.jobs.poll();                        // the stray bit is cleared, the mask restored
  CHECK(rig.gpu.registers().peek(reg::kJobIrqRawstat) == 0 && rig.gpu.registers().peek(reg::kJobIrqMask) == 0x00070007);
}

#ifndef MALI_JM_NO_THREADS
void test_threads() {
  Rig rig;
  hardware::driver::DeferredWork work;
  CHECK(work.start("mali-job", &MaliValhallJmJobManager::work_routine, &rig.jobs));
  rig.jobs.set_work(&work);
  constexpr uint32_t kThreads = 4, kChains = 40;
  std::vector<std::unique_ptr<Context>> contexts;
  for (uint32_t t = 0; t < kThreads; ++t) contexts.push_back(std::make_unique<Context>(rig));
  std::vector<std::thread> threads;
  std::atomic<uint32_t> done{0};
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      Context& ctx = *contexts[t];
      for (uint32_t i = 0; i < kChains; ++i) {
        MaliValhallJmChainBuilder chain = ctx.writes(4096 * (i % 8), 1, 1000 * t + i);
        uint64_t fence = 0;
        const uint32_t slot = 1 + ((t + i) & 1);
        SubmitError error;
        while ((error = rig.jobs.submit(ctx.submission(chain, slot), &fence)) == SubmitError::QueueFull) std::this_thread::yield();
        if (error != SubmitError::None) { CHECK(false); continue; }
        if (rig.jobs.wait(slot, fence, 10'000'000) == FenceStatus::Done && ctx.word(0) == 1000 * t + i) ++done;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(done == kThreads * kChains);
  CHECK(rig.jobs.idle());
  work.stop();
  rig.jobs.set_work(nullptr);
  CHECK(rig.gpu.violations().empty());
}
#endif

}  // namespace

// --- Protected mode (15.7)

void test_protected_mode_transitions() {
  Rig rig;
  Context ctx(rig);
  rig.gpu.hold_jobs = true;
  MaliValhallJmChainBuilder a = ctx.writes(0, 1, 1), p = ctx.writes(4096, 2, 50), b = ctx.writes(8192, 1, 3), c = ctx.writes(12288, 1, 4);
  ChainSubmission protected_chain = ctx.submission(p);
  protected_chain.protected_mode = true;
  protected_chain.memory = ConstByteView();   // protected memory: not walked by the CPU
  protected_chain.job_types = 1u << desc::JobType::kWriteValue;
  uint64_t fa = 0, fp = 0, fb = 0, fc = 0;
  CHECK(rig.jobs.submit(ctx.submission(a), &fa) == SubmitError::None);
  CHECK(rig.jobs.submit(protected_chain, &fp) == SubmitError::None);
  CHECK(rig.jobs.submit(ctx.submission(b), &fb) == SubmitError::None);
  // Slot 2's normal chain is held back too: a protected chain is waiting.
  CHECK(rig.jobs.submit(ctx.submission(c, 2), &fc) == SubmitError::None);
  CHECK(rig.jobs.on_hardware(1) == 1 && rig.jobs.on_hardware(2) == 0);
  CHECK(rig.hooks.enters == 0 && !rig.jobs.protected_mode());
  // a ends: every slot is empty, the GPU enters protected mode and the protected chain starts alone.
  rig.gpu.run_slot(1);
  rig.jobs.poll();
  CHECK(rig.jobs.timeline(1).finished(fa));
  CHECK(rig.hooks.enters == 1 && rig.jobs.protected_mode() && rig.jobs.protected_entries() == 1 && rig.gpu.in_protected_mode());
  CHECK(rig.jobs.on_hardware(1) == 1 && rig.jobs.on_hardware(2) == 0);
  {
    const auto started = rig.gpu.started_chains();
    CHECK(started.size() == 2 && started[1].head == p.first() && started[1].in_protected_mode && (started[1].config & (1u << 15)) != 0);
    CHECK((started[0].config & (1u << 15)) == 0);
  }
  // The protected chain ends: the GPU is reset out of protected mode before b and c start, in normal mode.
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(1);
  CHECK(rig.jobs.wait(1, fp, 1'000'000) == FenceStatus::Done);
  CHECK(rig.jobs.wait(1, fb, 1'000'000) == FenceStatus::Done);
  CHECK(rig.jobs.wait(2, fc, 1'000'000) == FenceStatus::Done);
  CHECK(rig.hooks.exits == 1 && !rig.jobs.protected_mode() && !rig.gpu.in_protected_mode());
  CHECK(ctx.word(0) == 4 || ctx.word(0) == 3);                           // b and c both write word 0, in either order
  CHECK(ctx.word(1) == 51);                                              // the protected chain ran
  CHECK(le32(ConstByteView(ctx.job_memory.view()), 4096) == 0);          // ... without writing its headers back
  CHECK(le32(ConstByteView(ctx.job_memory.view()), 0) == 1);             // a normal chain does write them
  for (const auto& started : rig.gpu.started_chains()) {
    if (started.head != p.first()) CHECK(!started.in_protected_mode && (started.config & (1u << 15)) == 0);
  }
  CHECK(rig.hooks.resets == 0);
  CHECK(rig.gpu.violations().empty());
}

void test_protected_mode_refused() {
  Rig rig;
  Context ctx(rig);
  rig.hooks.refuse_protected = true;
  MaliValhallJmChainBuilder p = ctx.writes(0, 1, 9), q = ctx.writes(4096, 1, 10), b = ctx.writes(8192, 1, 11);
  ChainSubmission first = ctx.submission(p), second = ctx.submission(q);
  first.protected_mode = second.protected_mode = true;
  uint64_t fp = 0, fq = 0, fb = 0;
  rig.gpu.hold_jobs = true;
  CHECK(rig.jobs.submit(ctx.submission(b, 2), &fb) == SubmitError::None);
  CHECK(rig.jobs.submit(first, &fp) == SubmitError::None);
  CHECK(rig.jobs.submit(second, &fq) == SubmitError::None);
  rig.gpu.hold_jobs = false;
  rig.gpu.run_slot(2);
  CHECK(rig.jobs.wait(2, fb, 1'000'000) == FenceStatus::Done);
  // Both protected chains are failed at the first refusal; nothing ran in protected mode.
  CHECK(rig.jobs.wait(1, fp, 1'000'000) == FenceStatus::Failed);
  CHECK(rig.jobs.wait(1, fq, 0) == FenceStatus::Failed);
  CHECK(rig.jobs.last_failure().status == kJsStatusUnknown);
  CHECK(rig.hooks.enters == 1 && rig.jobs.protected_refusals() == 1 && !rig.jobs.protected_mode());
  CHECK(rig.gpu.protected_entries() == 0);
  CHECK(ctx.word(0) == 11);
  // A normal chain afterwards runs at once.
  uint64_t fd = 0;
  CHECK(rig.jobs.submit(ctx.submission(ctx.writes(12288, 1, 12)), &fd) == SubmitError::None);
  CHECK(rig.jobs.wait(1, fd, 1'000'000) == FenceStatus::Done && ctx.word(0) == 12);
  CHECK(rig.jobs.idle());
  CHECK(rig.gpu.violations().empty());
}

void test_protected_mode_exit_failure_and_timeout() {
  {
    // The exit's reset fails: the device is lost and the normal chain behind fails.
    Rig rig;
    Context ctx(rig);
    rig.hooks.fail_exit = true;
    MaliValhallJmChainBuilder p = ctx.writes(0, 1, 1), b = ctx.writes(4096, 1, 2);
    ChainSubmission chain = ctx.submission(p);
    chain.protected_mode = true;
    uint64_t fp = 0, fb = 0;
    CHECK(rig.jobs.submit(chain, &fp) == SubmitError::None);
    CHECK(rig.jobs.wait(1, fp, 1'000'000) == FenceStatus::Done);
    CHECK(rig.jobs.submit(ctx.submission(b), &fb) == SubmitError::None);
    CHECK(rig.jobs.wait(1, fb, 1'000'000) == FenceStatus::Failed);
    CHECK(rig.jobs.device_lost() && rig.hooks.exits == 1);
    CHECK(rig.gpu.registers().peek(reg::kJobIrqMask) == 0);
  }
  {
    // A protected chain that hangs: the recovery's reset ends protected mode; the next protected chain enters it again.
    Rig rig;
    Context ctx(rig);
    MaliValhallJmChainBuilder p = ctx.writes(0, 1, 1), q = ctx.writes(4096, 1, 2);
    rig.gpu.hang_at.push_back(p.first());
    ChainSubmission first = ctx.submission(p), second = ctx.submission(q);
    first.protected_mode = second.protected_mode = true;
    uint64_t fp = 0, fq = 0;
    CHECK(rig.jobs.submit(first, &fp) == SubmitError::None);
    CHECK(rig.jobs.wait(1, fp, 3'000'000) == FenceStatus::Failed);
    CHECK(rig.hooks.resets >= 1 && !rig.jobs.protected_mode() && !rig.gpu.in_protected_mode());
    CHECK(rig.jobs.submit(second, &fq) == SubmitError::None);
    CHECK(rig.jobs.wait(1, fq, 1'000'000) == FenceStatus::Done);
    CHECK(rig.hooks.enters >= 2 && rig.jobs.protected_mode());
    CHECK(ctx.word(0) == 2);
    CHECK(rig.gpu.violations().empty());
  }
}

int main() {
  test_chain_layout();
  test_chain_too_many_jobs();
  test_chain_validator_truncation_and_bit_flips();
  test_submit_sequence_and_completion();
  test_two_chains_and_merged_completion();
  test_failure_parks_and_restarts_queued_chain();
  test_job_bus_fault_reset();
  test_translation_fault_fails_chain();
  test_timeout_soft_stop_reset_and_resume();
  test_reset_failure_loses_device();
  test_cancel_context();
  test_refusals();
  test_address_spaces_run_out();
  test_cycle_counter_requirement();
  test_polling_without_interrupts();
  test_interrupt_routine();
  test_protected_mode_transitions();
  test_protected_mode_refused();
  test_protected_mode_exit_failure_and_timeout();
#ifndef MALI_JM_NO_THREADS
  test_threads();
#endif
  if (g_failed) {
    printf("MaliValhallJmJobManagerTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("MaliValhallJmJobManagerTest: all passed\n");
  return 0;
}
