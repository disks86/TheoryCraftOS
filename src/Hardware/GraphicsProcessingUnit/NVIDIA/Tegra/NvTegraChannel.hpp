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

// One host1x channel (docs/Hardware/Nvidia/Tegra.md 7.1 step 8, 10.2-10.6): its push buffer and CDMA, the submit sequence of the hardware revision,
// the jobs in flight tracked by their syncpoint end values, and the timeout recovery.
//
//   NvTegraCommand commands[] = {{NvTegraCommandKind::Gather, words, gather_bus}};
//   NvTegraJob job;  job.engine_class = host1x_class::kVic;  job.syncpoint = id;  job.increments = 1;  job.commands = commands;
//   NvTegraJobHandle handle;
//   if (channel.submit(job, &handle) != NvTegraSubmitError::None) ...
//   channel.update();                                    // from the syncpoint interrupt's deferred work, the housekeeping thread or a wait loop
//   if (channel.wait(handle, 1'000'000) != driver::FenceStatus::Done) ...   // Failed: the job timed out and was recovered, or the channel stopped
//
// A job that is not finished `timeout_us` after it reached the head of the queue is taken for hung (10.3 "Timeout handling"). Jobs complete in queue
// order (one channel fetches in order), so the fences of a channel are signalled in order; a job cancelled by the recovery keeps its place and is
// signalled failed when the fetcher has passed it.
//
// Lock order: the channel's mutex -> the shared sync mutex (registers several channels share: CMDPROC_STOP on HW01-05, the gather filter bitmap on
// HW06+) -> a fence timeline's mutex. The syncpoint interrupt routine takes none of them.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraPushBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSyncpoints.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kChannelQueueDepth = 64;
inline constexpr uint32_t kMaxJobCommands = 256;
inline constexpr uint64_t kDefaultJobTimeoutUs = 10'000'000;   // 10 s (17.2)
inline constexpr uint32_t kInvalidStreamId = 0x1FFFFF;          // the pre-fence's SETSTRMID (10.6)
inline constexpr uint32_t kThiStreamId0 = 0x30;                 // the engines' stream-ID register (13)

enum class NvTegraCommandKind : uint8_t {
  Gather,         // `words` words at bus address `address`
  Wait,           // wait until `syncpoint` reaches `value`
  WaitRelative,   // wait until the job's own syncpoint has seen `value` of the job's increments
};

struct NvTegraCommand {
  NvTegraCommandKind kind = NvTegraCommandKind::Gather;
  uint32_t words = 0;
  uint64_t address = 0;
  uint32_t syncpoint = 0;
  uint32_t value = 0;
};

struct NvTegraJob {
  uint32_t engine_class = 0;
  uint32_t syncpoint = 0;
  uint32_t increments = 0;                     // the INCR_SYNCPTs of the job's own syncpoint in its gathers
  ArrayView<const NvTegraCommand> commands;
  bool serialize = false;                      // HW01-05: wait for every earlier increment of the syncpoint first (10.5 step 1)
  int32_t syncpoint_base = -1;                 // HW01-05: a base to load with the start value (10.5 step 2)
  bool syncpoint_recovery = false;             // legacy SUBMIT: on a timeout the CPU completes the syncpoint (10.3)
  uint32_t stream_id = kStreamIdBypass;        // HW06+: the job's memory context, or the engine's fallback
  uint32_t engine_stream_id_offset = kThiStreamId0;   // HW06+: the engine register SETSTRMID writes (bytes)
  uint64_t timeout_us = kDefaultJobTimeoutUs;
};

struct NvTegraJobHandle {
  uint64_t fence = 0;      // on the channel's timeline; 0: no job
  uint32_t syncpoint = 0;
  uint32_t end = 0;        // the syncpoint value at which the job is done (DRM_TEGRA_SUBMIT's fence)
};

enum class NvTegraSubmitError : uint8_t {
  None,
  Stopped,           // the channel is not running
  BadJob,            // no commands, too many, a relative wait on another syncpoint, a syncpoint this OS does not own or did not allocate
  SyncpointLocked,   // a job on this syncpoint was cancelled; free it first (10.3)
  GatherAddress,     // HW01-05: a gather above 4 GiB (the GATHER opcode takes 32-bit addresses, 4.1)
  Busy,              // the push buffer or the job queue is full: try again when jobs completed
};
const char* submit_error_name(NvTegraSubmitError error);

// What a channel's registers say, for hang dumps (5.1, 5.2 "FIFO peek"). Taken by dump(), and kept by the timeout recovery as it was when the hung job
// was found (after CMDPROC_STOP, before the freeze).
inline constexpr uint32_t kDumpFifoWords = 32;
struct NvTegraChannelDump {
  uint32_t channel = 0;
  uint64_t dma_start = 0;
  uint32_t dma_put = 0, dma_get = 0, dma_end = 0, dma_ctrl = 0, fifo_status = 0;
  bool fifo_empty = false;
  // HW01-05: the command buffer state and the channel's slice of the command FIFO RAM, read through CFPEEK.
  bool legacy = false;
  uint32_t cb_read = 0, cb_offset = 0, cb_class = 0;
  uint32_t fifo_base = 0, fifo_limit = 0, peek_pointers = 0;
  uint32_t fifo_words[kDumpFifoWords] = {};
  uint32_t fifo_word_count = 0;
  uint32_t mlocks_held = 0;   // bit n: MLOCK_OWNER(n) names this channel
  // HW06+
  uint32_t cmdp_offset = 0, cmdp_class = 0, channel_status = 0;
  // The queue
  uint32_t queued = 0, head_syncpoint = 0, head_end = 0, head_value = 0, head_class = 0;
};

struct NvTegraChannelStatistics {
  uint64_t submitted = 0, completed = 0, timed_out = 0, late = 0, cancelled = 0, recoveries = 0;
};

class NvTegraChannel {
 public:
  struct Config {
    const NvTegraSocInfo* soc = nullptr;
    uint32_t index = 0;                             // the channel number
    driver::IRegisterSpace* main = nullptr;         // the main aperture (HW01-05) or "vm" (HW06+): the channel's registers and the sync block
    driver::IRegisterSpace* hypervisor = nullptr;   // HW06+, when the OS owns it
    driver::IRegisterSpace* common = nullptr;       // HW08+
    NvTegraSyncpoints* syncpoints = nullptr;
    driver::ITimeSource* time = nullptr;
    kernel::Mutex* sync_mutex = nullptr;            // serializes the registers channels share
    uint32_t host1x_stream_id = kStreamIdBypass;    // HW06+: SMMU_STREAMID for the channel's own fetches
    uint32_t mlock_timeout = 0;                     // Tegra186: MLOCK_TIMEOUT (host1x kHz x 16 ms), 0: left as it is
  };

  NvTegraChannel() = default;
  ~NvTegraChannel() { stop(0); }
  NvTegraChannel(const NvTegraChannel&) = delete;
  NvTegraChannel& operator=(const NvTegraChannel&) = delete;

  // The push buffer and CDMA start (10.3). False: out of device memory (nothing is left allocated).
  [[nodiscard]] bool start(const Config& config, allocators::IAllocator& allocator);
  // Waits up to `drain_us` for the queued jobs, then freezes the channel, fails what is left, and stops the DMA (10.3 "Stop"). Idempotent.
  void stop(uint64_t drain_us);
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  uint32_t index() const { return config_.index; }

  [[nodiscard]] NvTegraSubmitError submit(const NvTegraJob& job, NvTegraJobHandle* handle);
  // Completed jobs off the queue and their fences signalled; the head job's threshold interrupt armed. Safe from any thread.
  void update();
  // The timeout recovery for a head job past its deadline (10.3). Safe from any thread.
  void check_timeout();
  // update() and check_timeout().
  void poll();
  // Waits for the job (polling the channel while it waits when nothing else does: `pump` true).
  [[nodiscard]] driver::FenceStatus wait(const NvTegraJobHandle& handle, uint64_t timeout_us, bool pump);
  // Every job finished (an idle channel is what suspend waits for).
  bool idle();
  // Runtime power: the DMA stopped (the queue is empty), and started again on an empty push buffer once the power is back (10.3 "Start").
  void pause();
  void restart();

  uint32_t queued();
  NvTegraChannelStatistics statistics();
  // The registers now (nothing when the channel is not running or is powered down: false).
  [[nodiscard]] bool dump(NvTegraChannelDump* out);
  // The dump the last timeout recovery took; false when there was none.
  [[nodiscard]] bool last_hang(NvTegraChannelDump* out);
  const NvTegraPushBuffer& push_buffer() const { return push_buffer_; }

 private:
  struct Job {
    uint64_t fence = 0;
    uint64_t deadline_us = 0;    // set when the job reaches the head
    uint64_t timeout_us = 0;
    uint32_t syncpoint = 0;
    uint32_t end = 0;
    uint32_t engine_class = 0;
    uint16_t first_slot = 0;
    uint16_t slots = 0;
    bool recovery = false;       // legacy syncpoint recovery
    bool cancelled = false;
  };

  // (the channel's mutex held for these)
  void cdma_start();
  void cdma_flush();
  void freeze();
  void resume_at(uint32_t get);
  void set_cmdproc_stop(bool stop);
  void prepare_job(uint32_t syncpoint);   // 7.1 step 8
  void dump_locked(NvTegraChannelDump* out);
  void release_owned_mlocks();            // HW01-05: MLOCKs MLOCK_OWNER says this channel holds
  void update_locked();
  bool fetcher_passed(const Job& job);
  void pop_head(bool failed);
  void start_head_timer();
  void cancel(Job& job);
  void recover(Job& hung);
  Job& at(uint32_t n) { return queue_[(head_ + n) % kChannelQueueDepth]; }

  Config config_;
  NvTegraHost1xLayout layout_;
  uint32_t base_ = 0;           // the channel's registers in `main`
  NvTegraPushBuffer push_buffer_;
  uint32_t flushed_ = 0;        // the DMAPUT last written (bytes)
  Job queue_[kChannelQueueDepth];
  uint32_t head_ = 0, count_ = 0;
  driver::FenceTimeline timeline_;
  NvTegraChannelStatistics statistics_;
  NvTegraChannelDump last_hang_;
  bool has_hang_ = false;
  kernel::Mutex mutex_;
  bool running_ = false;
  bool paused_ = false;     // the device is suspended: no register is touched
};

}  // namespace hardware::nv_tegra
