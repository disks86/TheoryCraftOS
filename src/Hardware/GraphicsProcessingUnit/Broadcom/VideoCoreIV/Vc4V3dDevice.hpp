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

// The V3D 2.x device (docs/Hardware/Broadcom/VideoCoreIV.md sections 6, 7, 9, 10, 14, 15 and 17): power that follows the work, the buffers, the job
// queues, completion from the interrupt, the binner's out-of-memory worker, the hang timer with its recovery, and the performance monitors.
//
//   Vc4V3dBuffer* color;  device.create_buffer(64 * 64 * 4, BufferKind::User, &color);
//   Vc4V3dSubmit submit;  ... (the client's lists; submit.buffers is ignored: the buffers come as the second argument)
//   uint64_t seqno;
//   if (device.submit(submit, buffers, 0, &seqno) != SubmitError::None) ...
//   if (device.wait(seqno, 1'000'000) != driver::FenceStatus::Done) ...    // Failed: the job was abandoned (hang, power failure, stop)
//
// A job is validated (Vc4V3dJob, 10.6) into job memory of its own and gets a rendering list built by the unit (10.4); then it joins the bin queue.
// Every job passes through the bin queue, so that jobs run strictly in order (10.1): one without a binning list moves on to the render queue when it
// reaches the head. CT0 bins one job while CT1 renders an earlier one (10.5); a bin job owns its binner slots until its render completes. Jobs are
// numbered with one 64-bit sequence (seqno) on a driver::FenceTimeline. At most kMaxJobsInFlight jobs are queued or running (10.7): submit() waits
// for the oldest to finish before taking another.
//
// Interrupts (14): the fast routine acknowledges INTCTL, masks OUTOMEM, and hands the causes to the thread half (driver::DeferredWork) - FLDONE moves
// the bin job on, FRDONE retires the render job. OUTOMEM goes to a second DeferredWork, the out-of-memory worker, which may wait up to 500 ms for a
// slot while renders complete. Where no thread can be started, or the line could not be attached, poll() does all of it, and wait() calls poll().
//
// Power (7, 15): the block is powered with the first job and drops its power kAutosuspendUs after the last one completes; suspend() and resume()
// are the system's sleep. Hang detection (15): a 100 ms timer compares CT0CA/CT1CA; the first stall clears ICC and UCC (GFXH-16), the second is a
// hang: the state is captured, the block reset (when there is a reset line), the bin job requeued and the render job retired as failed.
//
// Lock order: mutex_ (queues, registers, perfmons, power) -> the buffer manager's mutex, the fence timeline's mutex, the resource control's lock.
// The fast interrupt routine takes no lock. The device's own waits (the throttle, a binner slot, the out-of-memory worker, stop and suspend) never
// hold mutex_; the resource control may wait inside a power or reset call made under it (the PM sequences of section 15 take microseconds).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dBinnerPool.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dCore.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dJob.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::vc4_v3d {

inline constexpr uint32_t kMaxJobsInFlight = 5;            // 10.7 (Mesa's throttle)
inline constexpr uint64_t kAutosuspendUs = 40'000;          // 7, 15
inline constexpr uint64_t kHangCheckUs = 100'000;           // 15
inline constexpr uint64_t kOutOfMemoryWaitUs = 500'000;     // 14
inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint32_t kMaxPerfmons = 16;
inline constexpr uint32_t kMaxPerfCounters = 16;

enum class SubmitError : uint8_t {
  None,
  Stopped,        // not started, stopping or suspended
  BadBuffer,      // a buffer that is not the device's, is being destroyed, or was purged
  BadPerfmon,     // a perfmon id that does not exist
  Busy,           // kMaxJobsInFlight jobs did not drain, or no binner slot came free, within the wait
  OutOfMemory,
  Invalid,        // the job validator refused it (last_job_error() says why)
  NoPower,        // the block could not be powered
};
const char* submit_error_name(SubmitError error);

struct Vc4V3dStatistics {
  uint64_t jobs_submitted = 0, jobs_done = 0, jobs_failed = 0;
  uint64_t bin_jobs = 0, render_jobs = 0;
  uint64_t interrupts = 0, spurious_interrupts = 0;
  uint64_t out_of_memory = 0, out_of_memory_timeouts = 0;   // (out_of_memory: overflow slots handed to the binner)
  uint64_t stale_out_of_memory = 0;   // an OUTOMEM reported again after its supply (a second run of the fast routine): only re-armed
  uint64_t stall_cache_clears = 0, hangs = 0, resets = 0, reset_failures = 0;
  uint64_t power_ups = 0, power_downs = 0, power_failures = 0;
};

// What section 15 step 4 records for a hang (the GET_HANG_STATE of section 17 without the buffer list).
struct Vc4V3dHangState {
  bool valid = false;
  uint64_t bin_seqno = 0, render_seqno = 0;   // the jobs on the threads (0: none)
  uint32_t start_bin = 0, start_render = 0;   // their list addresses
  HangRegisters registers;
};

class Vc4V3dDevice {
 public:
  struct Config {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IRegisterSpace* registers = nullptr;      // the 4 KiB block
    DmaWindow window;
    // Power, clock and reset by the names the binding gives them (section 4). Without `resources` nothing is switched and the block is taken to be
    // powered and clocked as the firmware left it. A resource that answers Unsupported is taken the same way (and says so in clock_assumed()).
    driver::IResourceControl* resources = nullptr;
    const driver::PlatformDevice* device = nullptr;   // needed with `resources`
    bool has_power_domain = false, has_clock = false, has_reset = false;
    StringView power_domain, clock, reset;
    // The interrupt line; without it (or if it cannot be attached) the device polls.
    driver::IInterruptLines* interrupts = nullptr;
    bool has_interrupt = false;
    uint32_t interrupt = 0;
    bool level = true, active_high = true;
    uint8_t expected_version = 0;                     // 21 or 26 to insist on the compatible's version; 0 accepts either
  };
  enum class StartError : uint8_t { None, BadConfig, OutOfMemory, NoPower, WrongIdent, AlreadyStarted };
  static const char* start_error_name(StartError error);

  Vc4V3dDevice() = default;
  ~Vc4V3dDevice() { stop(); }
  Vc4V3dDevice(const Vc4V3dDevice&) = delete;
  Vc4V3dDevice& operator=(const Vc4V3dDevice&) = delete;

  // The bind of section 7: line attached, block powered (power domain, clock, VPMBASE = 0, interrupts), IDENT0 checked (a wrong one drops the power
  // and fails), BPOA = BPOS = 0; then the block stays up for kAutosuspendUs. A failure leaves nothing powered, attached or allocated.
  [[nodiscard]] StartError start(const Config& config);
  // The unbind of section 7: no new jobs, the queued ones finish (or hang and are recovered) within a bound, what is left is failed; interrupts off,
  // BPOA = BPOS = 0, power off, the line detached, the binner pool and every remaining buffer freed. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }

  const Identity& identity() const { return identity_; }
  bool interrupt_driven() const { return line_attached_; }
  bool threaded() const { return __atomic_load_n(&threaded_, __ATOMIC_ACQUIRE); }
  bool clock_assumed() const { return clock_assumed_; }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }

  // --- buffers (section 9). The binner pool is allocated with the first buffer, as Linux does ("First use", 7).
  [[nodiscard]] BufferError create_buffer(uint32_t bytes, BufferKind kind, Vc4V3dBuffer** out);
  [[nodiscard]] BufferError create_shader_buffer(ConstByteView code, Vc4V3dBuffer** out);
  [[nodiscard]] BufferError destroy_buffer(Vc4V3dBuffer* buffer) { return buffers_ ? buffers_->destroy(buffer) : BufferError::NotFound; }
  [[nodiscard]] BufferError madvise(Vc4V3dBuffer* buffer, Madvise advice, bool* retained) {
    if (!buffers_) [[unlikely]] {
      *retained = false;
      return BufferError::NotFound;
    }
    return buffers_->madvise(buffer, advice, retained);
  }
  Vc4V3dBufferManager* buffers() { return buffers_.get(); }

  // --- jobs (section 10). `buffers` are the job's buffer list (the handles of drm_vc4_submit_cl); `perfmon` 0 for none.
  [[nodiscard]] SubmitError submit(const Vc4V3dSubmit& submit, ArrayView<Vc4V3dBuffer* const> buffers, uint32_t perfmon, uint64_t* seqno);
  JobError last_job_error() const { return static_cast<JobError>(__atomic_load_n(&last_job_error_, __ATOMIC_RELAXED)); }
  // WAIT_SEQNO: TimedOut only if `timeout_us` runs out first.
  [[nodiscard]] driver::FenceStatus wait(uint64_t seqno, uint64_t timeout_us);
  uint64_t finished_seqno() const { return timeline_.last_signalled(); }
  uint64_t last_seqno() const { return timeline_.last_created(); }
  // Completions, the out-of-memory worker, the hang timer and the autosuspend, done in the caller. Safe from any thread.
  void poll();

  // --- performance monitors (section 17): 1..16 events below Vc4V3dCore::kPerfEvents.
  [[nodiscard]] uint32_t create_perfmon(ArrayView<const uint8_t> events);   // 0: refused (bad events, or kMaxPerfmons exist)
  [[nodiscard]] bool destroy_perfmon(uint32_t id);                          // false: unknown, or a queued job uses it
  // The accumulated values (one per event). A perfmon that is counting right now is read once the jobs using it are done; until then false.
  [[nodiscard]] bool perfmon_values(uint32_t id, ArrayView<uint64_t> out);

  // --- power (section 15)
  // System sleep: no new jobs; the queued ones finish (or are recovered from a hang) within a bound; the block is powered down. False if it would not
  // go quiet: then it keeps running and takes jobs again.
  [[nodiscard]] bool suspend();
  void resume();

  Vc4V3dStatistics statistics() const;
  Vc4V3dHangState hang_state() const;
  uint32_t binner_slots_used() const { return pool_.used_mask(); }

 private:
  struct Job {
    explicit Job(allocators::IAllocator& allocator) : buffers(allocator) {}
    uint64_t seqno = 0;
    driver::DmaBuffer memory, rcl;
    uint32_t bcl_start = 0, bcl_end = 0, rcl_start = 0, rcl_end = 0;
    uint32_t slots = 0;       // binner slots it owns (bit n = slot n)
    uint32_t perfmon = 0;
    List<Vc4V3dBuffer*> buffers;
  };
  // A queue of job pointers in order; at most kMaxJobsInFlight are anywhere at once.
  struct JobQueue {
    static constexpr uint32_t kCapacity = 8;
    Job* items[kCapacity] = {};
    uint32_t head = 0, count = 0;
    Job* front() const { return count ? items[head] : nullptr; }
    Job* back() const { return count ? items[(head + count - 1) % kCapacity] : nullptr; }
    bool push(Job* job) {
      if (count == kCapacity) [[unlikely]] return false;
      items[(head + count) % kCapacity] = job;
      ++count;
      return true;
    }
    Job* pop() {
      if (count == 0) [[unlikely]] return nullptr;
      Job* job = items[head];
      head = (head + 1) % kCapacity;
      --count;
      return job;
    }
  };
  struct Perfmon {
    uint32_t id = 0;   // 0: unused
    uint8_t events[kMaxPerfCounters] = {};
    uint32_t count = 0;
    uint64_t totals[kMaxPerfCounters] = {};
  };

  static bool interrupt_routine(void* context);
  static void work_routine(void* context);
  static void out_of_memory_routine(void* context);
  static void housekeeping_main(void* context);

  // (mutex_ held)
  [[nodiscard]] bool power_up();
  void power_down();
  void service();                           // the causes the fast routine collected
  void start_bin();                         // the head of the bin queue, if the bin thread is idle and its perfmon allows
  void start_render();                      // the head of the render queue, if the render thread is idle
  void retire(Job* job, bool failed);
  void free_job(Job* job);
  void check_hang();
  void recover();
  bool pipeline_idle() const;
  void switch_perfmon(uint32_t id);         // stop the active one (capturing), start `id` (0: none)
  void stop_active_perfmon(bool capture);
  Perfmon* find_perfmon(uint32_t id);
  bool perfmon_in_use(uint32_t id) const;
  void arm_hang_timer();
  [[nodiscard]] bool ensure_pool();
  void fail_all_jobs();

  void housekeep();                         // the hang timer and the autosuspend; takes mutex_
  void process_interrupts();                // poll the block when the line is not attached, then service(); takes mutex_
  [[nodiscard]] bool supply_overflow();     // one try of the out-of-memory worker; takes mutex_
  void out_of_memory_worker();
  [[nodiscard]] bool wait_until_quiet(uint64_t limit_us);
  void wait_slice();                        // one step of a wait: poll (no thread) or sleep (threads)

  Config config_;
  allocators::IAllocator* allocator_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  UniquePointer<Vc4V3dCore> core_;
  UniquePointer<Vc4V3dBufferManager> buffers_;
  UniquePointer<Hive<Job>> jobs_;
  Vc4V3dBinnerPool pool_;
  Identity identity_;
  driver::FenceTimeline timeline_;
  driver::DeferredWork work_;
  driver::DeferredWork oom_work_;
  kernel::Thread* housekeeping_ = nullptr;
  mutable kernel::Mutex mutex_;

  // Touched by the fast routine: each on a line of its own.
  alignas(kCacheLineSeparation) uint32_t pending_causes_ = 0;
  alignas(kCacheLineSeparation) uint32_t in_routine_ = 0;
  uint64_t spurious_ = 0;
  // poll() from client threads against stop(): stop() raises tearing_down_, then waits until no poll() is inside.
  alignas(kCacheLineSeparation) uint32_t pollers_ = 0;
  bool tearing_down_ = false;
  bool threaded_ = false;
  alignas(kCacheLineSeparation) bool powered_ = false;

  // (mutex_ guards the rest)
  JobQueue bin_queue_, render_queue_;
  bool bin_running_ = false, render_running_ = false;   // the fronts of the queues are on the threads
  uint32_t in_flight_ = 0;                              // jobs admitted (queued, running, or being prepared by submit())
  int32_t overflow_slot_ = -1;                          // the slot the binner holds through BPOA/BPOS
  bool oom_pending_ = false;                            // the out-of-memory worker was signalled and has not supplied a slot yet
  uint32_t active_count_ = 0;                           // counters of the active perfmon
  Perfmon perfmons_[kMaxPerfmons];
  uint32_t next_perfmon_id_ = 1;
  uint32_t active_perfmon_ = 0;
  bool hang_armed_ = false, hang_cleared_ = false;
  uint64_t hang_checked_us_ = 0;
  uint32_t hang_ct0ca_ = 0, hang_ct1ca_ = 0;
  uint64_t idle_since_us_ = 0;
  Vc4V3dHangState hang_state_;
  Vc4V3dStatistics statistics_;
  bool started_ = false;
  bool accepting_ = false;
  bool stopping_ = false;
  bool stop_claimed_ = false;
  bool line_attached_ = false;
  bool power_on_called_ = false, clock_on_called_ = false;
  bool clock_assumed_ = false;
  uint8_t last_job_error_ = 0;   // a JobError (stored as its value: written by concurrent submits)
  void note_job_error(JobError error) { __atomic_store_n(&last_job_error_, static_cast<uint8_t>(error), __ATOMIC_RELAXED); }
};

}  // namespace hardware::vc4_v3d
