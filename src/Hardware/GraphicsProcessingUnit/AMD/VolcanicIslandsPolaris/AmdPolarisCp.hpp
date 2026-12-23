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
// The command processor of a GFX8 chip (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.4.7, 7.6, 10.1, 10.5 to 10.8, 14.2, 14.3): the
// rings (graphics, KIQ, kernel compute queues) with their memory, submission with the 256-dword padding, fences, the write-pointer
// publishing of 10.7 (doorbell; CP_RB0_WPTR with a read-back on Topaz), the ring and IB tests of 10.8; the queue assignment of 10.6, the
// MQD of 10.5 with its direct commit (the Tonga EOP erratum) and direct deactivation; the graphics ring bring-up with its start stream,
// the KIQ bring-up, the compute queues mapped through the KIQ; the end-of-pipe and privileged-fault interrupts; and the shutdown of 7.6.
//
// Threads: a ring's submissions are serialized by its mutex (a submission waiting for room keeps it and may sleep: never call from an
// interrupt routine); fence reads are lock-free. The engine control (start, stop) runs in one thread while no submission is in progress.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_polaris {

inline constexpr uint64_t kCpRingBytes = 64 * 1024;            // the unit's choice: the document gives no size (status file)
inline constexpr uint64_t kCpRingMinBytes = 4096, kCpRingMaxBytes = 2u << 20;
inline constexpr uint32_t kCpStagingDwords = 2048;             // the largest submission one call may build (the start stream fits)
inline constexpr uint32_t kMaxKernelComputeRings = 8;
inline constexpr uint32_t kDefaultKernelComputeRings = 8;      // num_kcq (10.6)
inline constexpr uint32_t kPipesPerMec = 4, kQueuesPerPipe = 8;
inline constexpr uint32_t kEopBytes = 4096;                    // one EOP buffer per queue (10.5)
inline constexpr uint32_t kCpUnhaltDelayUs = 50, kCpRptrSettleUs = 1000;
inline constexpr uint32_t kMqdHeader = 0xC0310800;
inline constexpr uint32_t kMqdPreloadSize = 0x53;
inline constexpr uint32_t kGrbmStatus2Idle = 0x8;              // 7.6: GRBM_STATUS2 reads 0x8 when the RLC is idle
inline constexpr uint32_t kDequeueDrain = 1, kDequeueResetWaves = 2;   // CP_HQD_DEQUEUE_REQUEST values (10.5)

enum class CpStatus : uint8_t {
  Done,
  BadArgument,   // a ring that is not a power of two in range, an unaligned address, a missing doorbell BAR or queue memory
  NotRunning,    // the ring was not started (or was stopped)
  RingFull,      // the CP did not free room within usec_timeout
  TooLong,       // the commands (with padding and fence) do not fit the staging area or the ring
  BuildFailed,   // the caller's builder returned false or overran the writer
  Timeout,       // a test, a fence or an idle wait ran out
  WrongValue,    // the test slot holds something else after the fence signalled
  NoQueue,       // 10.6: no free queue for the KIQ
};
const char* cp_status_name(CpStatus status);

// A queue of the MEC: `me` 1 (MEC1) or 2 (MEC2), pipe 0..3, queue 0..7. The graphics ring is ME 0.
struct CpQueueId {
  uint32_t me = 0, pipe = 0, queue = 0;
};

// 10.6: the kernel's compute rings and the KIQ.
struct CpQueueAssignment {
  CpQueueId compute[kMaxKernelComputeRings];
  uint32_t compute_count = 0;
  CpQueueId kiq;
  bool spread = false;   // ring i on pipe i % 4, queue i / 4 (two-MEC parts other than Polaris 11)
};
// `num_kcq` outside 0..8 means 8. NoQueue when no queue is left for the KIQ (cannot happen with the chips' MEC counts).
[[nodiscard]] CpStatus assign_cp_queues(const ChipInfo& info, uint32_t num_kcq, CpQueueAssignment* out);
// The doorbell of kernel compute ring i: 0x10 + i (10.1).
inline constexpr uint32_t compute_ring_doorbell(uint32_t ring) { return reg::kDoorbellMecRing0 + ring; }
// 10.6 step 1: the low byte of RLC_CP_SCHEDULERS = queue | pipe << 3 | me << 5 (the other bytes kept).
uint32_t rlc_cp_schedulers_value(uint32_t current, const CpQueueId& kiq);

// The write-back page of a ring (4 KiB): the read pointer the CP writes back, the write-pointer shadow, the fence the ring's fences
// write, and the slot of the IB test.
inline constexpr uint64_t kCpWbRptr = 0, kCpWbWptr = 8, kCpWbFence = 16, kCpWbTest = 24, kCpWbBytes = 32;

struct CpRingConfig {
  ByteView ring;                    // power of two, kCpRingMinBytes..kCpRingMaxBytes
  uint64_t ring_address = 0;        // 256-byte aligned, 40 bits
  ByteView writeback;               // at least kCpWbBytes
  uint64_t writeback_address = 0;   // 8-byte aligned
  // Compute queues and the KIQ only.
  ByteView mqd;                     // vi_mqd_allocation (at least its dwords * 4)
  uint64_t mqd_address = 0;         // 256-byte aligned
  ByteView eop;                     // kEopBytes
  uint64_t eop_address = 0;         // 256-byte aligned
};
[[nodiscard]] bool cp_ring_config_valid(const CpRingConfig& config, bool queue);

// The ring, its write-back page and (queues) the MQD and EOP pages in one block mapped into the GART (10.1: VMID 0).
class AmdPolarisCpRingMemory {
 public:
  [[nodiscard]] VmResult allocate(allocators::IAllocator& allocator, AmdPolarisGart& gart, bool queue, uint64_t ring_bytes = kCpRingBytes);
  void release() {
    buffer_.release();
    config_ = CpRingConfig{};
  }
  const CpRingConfig& config() const { return config_; }

 private:
  AmdPolarisGartBuffer buffer_;
  CpRingConfig config_;
};

// ------------------------------------------------------------------------------------------------------------------- 10.5 MQD

struct MqdParams {
  CpQueueId id;
  uint32_t doorbell = 0;
  bool kiq = false;
  bool high_priority = false;   // compute ring 0 when more than one compute ring exists
  uint64_t mqd_address = 0, eop_address = 0, ring_address = 0, ring_bytes = 0, rptr_address = 0, wptr_address = 0;
};
inline constexpr uint32_t kMqdAllocationDwords = reg::vi_mqd_allocation::kDwords;
// 10.5 table into `mqd` (kMqdAllocationDwords words, zeroed first): the "current register values" are read, so the queue must be
// selected (SRBM_GFX_CNTL). False (nothing read or written) for a bad parameter.
[[nodiscard]] bool mqd_init(AmdPolarisAccess& access, const MqdParams& params, ArrayView<uint32_t> mqd);
// The direct commit of 10.5, queue selected. `tonga`: the EOP read/write pointers are left untouched.
void mqd_commit(AmdPolarisAccess& access, ArrayView<const uint32_t> mqd, bool tonga);
// Direct deactivation, queue selected: request, poll CP_HQD_ACTIVE, then 0 to DEQUEUE_REQUEST, PQ_RPTR and PQ_WPTR. False when the
// queue did not go inactive within usec_timeout (the three registers are cleared all the same).
[[nodiscard]] bool mqd_deactivate(AmdPolarisAccess& access, uint32_t request);
// The MQD word that holds register `index` (CP_MQD_BASE_ADDR .. CP_HQD_EOP_DONES); false outside.
[[nodiscard]] bool mqd_word_of_register(uint32_t index, uint32_t* word);

// ------------------------------------------------------------------------------------------------------------------- rings

class AmdPolarisCpRing {
 public:
  AmdPolarisCpRing(AmdPolarisAccess& access, driver::IRegisterSpace* doorbells) : access_(access), doorbells_(doorbells) {}
  AmdPolarisCpRing(const AmdPolarisCpRing&) = delete;
  AmdPolarisCpRing& operator=(const AmdPolarisCpRing&) = delete;

  Pm4Ring kind() const { return kind_; }
  const CpQueueId& id() const { return id_; }
  uint32_t doorbell() const { return doorbell_; }
  const CpRingConfig& config() const { return config_; }
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  void set_running(bool running) { __atomic_store_n(&running_, running, __ATOMIC_RELEASE); }

  // The engine control's part: memory, kind, queue and doorbell; pointers at 0, write-back slots cleared. `register_publish`: the Topaz
  // graphics ring (CP_RB0_WPTR instead of a doorbell). Not running yet.
  void attach(const CpRingConfig& config, Pm4Ring kind, const CpQueueId& id, uint32_t doorbell, bool register_publish);
  // 7.4.7 step 3.9: every ring word a one-word NOP.
  void fill_with_nops();

  // One submission: `build(writer, position)` writes packets (position: the ring dword index its first word lands on), then with
  // `fence` the ring's fence of the next sequence (graphics: the EOP pair with an interrupt; compute: RELEASE_MEM with an interrupt; KIQ:
  // WRITE_DATA, polled), then NOP padding to 256 dwords; then the words are copied into the ring and the write pointer published.
  template <class Build>
  [[nodiscard]] CpStatus submit(Build&& build, bool fence = false, uint32_t* sequence = nullptr) {
    kernel::ScopedMutex guard(mutex_);
    if (!running()) [[unlikely]] return CpStatus::NotRunning;
    AmdPolarisCommandWriter writer(ArrayView<uint32_t>(staging_, kCpStagingDwords));
    if (!build(writer, uint64_t{wptr_}) || !writer.ok()) [[unlikely]] return CpStatus::BuildFailed;
    return finish_locked(writer, fence, sequence);
  }

  uint32_t read_pointer() const;   // dword index from the write-back slot
  uint32_t write_pointer() const { return __atomic_load_n(&wptr_, __ATOMIC_ACQUIRE); }
  uint32_t free_dwords() const;

  uint32_t last_sequence() const { return __atomic_load_n(&sequence_, __ATOMIC_ACQUIRE); }
  uint32_t fence_value() const;
  bool fence_signaled(uint32_t sequence) const { return static_cast<int32_t>(fence_value() - sequence) >= 0; }
  // False on a timeout, and for a fence the recovery abandoned (fence_failed()).
  [[nodiscard]] bool wait_fence(uint32_t sequence, uint64_t timeout_us = kUsecTimeout);
  // 15.6 recovery: the fences emitted and not yet signalled are lost with the reset; they report failure from now on (FenceTimeline's
  // rule: an abandoned job is signalled as failed), the latest such window only.
  void abandon_pending();
  bool fence_failed(uint32_t sequence) const;
  // Source 181 for this ring.
  void on_end_of_pipe();
  uint64_t end_of_pipe_interrupts() const { return __atomic_load_n(&eops_, __ATOMIC_RELAXED); }
  uint32_t signaled_at_last_interrupt() const { return __atomic_load_n(&eop_value_, __ATOMIC_ACQUIRE); }

  // 10.8: SCRATCH_REG0 = 0xCAFEDEAD, SET_UCONFIG_REG of 0xDEADBEEF, poll up to usec_timeout.
  [[nodiscard]] CpStatus ring_test();
  // 10.8 IB test (graphics and compute rings): an IB (`ib`, 32-byte aligned GPU address, at least 8 dwords) holding WRITE_DATA of
  // 0xDEADBEEF to the test slot preset to 0xCAFEDEAD; run with VMID 0 and a fence; wait for the fence, compare.
  [[nodiscard]] CpStatus ib_test(ByteView ib, uint64_t ib_address, uint64_t timeout_us = kUsecTimeout);

  // The MQD the queue was built from (compute queues and the KIQ), kept to restore it after a reset (10.6).
  ArrayView<uint32_t> mqd() { return ArrayView<uint32_t>(mqd_, kMqdAllocationDwords); }
  // Copies mqd() into the queue's MQD memory.
  void store_mqd();

 private:
  [[nodiscard]] CpStatus finish_locked(AmdPolarisCommandWriter& writer, bool fence, uint32_t* sequence);
  [[nodiscard]] bool wait_room_locked(uint32_t needed);
  void copy_into_ring_locked(ArrayView<const uint32_t> words);
  void publish_locked();

  AmdPolarisAccess& access_;
  driver::IRegisterSpace* doorbells_;
  CpRingConfig config_;
  Pm4Ring kind_ = Pm4Ring::Graphics;
  CpQueueId id_;
  uint32_t doorbell_ = 0;
  bool register_publish_ = false;
  uint32_t mask_ = 0;
  uint32_t wptr_ = 0;
  uint32_t sequence_ = 0;
  uint32_t abandoned_first_ = 0, abandoned_last_ = 0;   // 0: none (sequences start at 1)
  bool running_ = false;
  uint64_t eops_ = 0;
  uint32_t eop_value_ = 0;
  kernel::Mutex mutex_;
  uint32_t staging_[kCpStagingDwords] = {};
  uint32_t mqd_[kMqdAllocationDwords] = {};
};

// ------------------------------------------------------------------------------------------------------------------- the engine

struct CpStartConfig {
  const GfxConfig* gfx = nullptr;               // hw_contexts for CP_MAX_CONTEXT, the engine counts for the RLC stop
  RasterPair raster;                            // SE 0 / SH 0 raster configuration for the start stream
  const CpRingConfig* graphics = nullptr;
  const CpRingConfig* kiq = nullptr;
  ArrayView<const CpRingConfig> compute;        // one per assigned compute ring
  bool restore_mqds = false;                    // 15.7 resume: queues with a saved MQD take it verbatim
};

class AmdPolarisCp {
 public:
  // `doorbells`: the doorbell BAR (compute queues and the KIQ always use doorbells; the graphics ring too except on Topaz).
  AmdPolarisCp(AmdPolarisAccess& access, driver::IRegisterSpace* doorbells);
  AmdPolarisCp(const AmdPolarisCp&) = delete;
  AmdPolarisCp& operator=(const AmdPolarisCp&) = delete;

  [[nodiscard]] CpStatus assign(uint32_t num_kcq = kDefaultKernelComputeRings);
  const CpQueueAssignment& queues() const { return queues_; }
  AmdPolarisCpRing& graphics() { return graphics_; }
  AmdPolarisCpRing& kiq() { return kiq_; }
  AmdPolarisCpRing& compute(uint32_t i) { return compute_[i < kMaxKernelComputeRings ? i : 0]; }
  uint32_t compute_count() const { return queues_.compute_count; }

  // 7.4.7 step 3 items 1 to 10: the graphics ring registers, the doorbell, the NOP fill, CP_MAX_CONTEXT / ENDIAN_SWAP / DEVICE_ID and
  // the un-halt. BadArgument (nothing written) for a bad configuration or a missing doorbell BAR (not Topaz).
  [[nodiscard]] CpStatus program_graphics(const CpRingConfig& config, const GfxConfig& gfx);
  // Step 3 item 11: the clear-state stream and SET_BASE of the CE partition on the graphics ring.
  [[nodiscard]] CpStatus start_graphics_stream(RasterPair raster);
  // 10.6 bring-up: RLC_CP_SCHEDULERS, then the KIQ's MQD built and committed directly. The ring takes submissions afterwards.
  [[nodiscard]] CpStatus start_kiq(const CpRingConfig& config);
  // 10.6 "on resume after reset": the saved MQD restored, the ring zeroed, committed again.
  [[nodiscard]] CpStatus restart_kiq();
  // 7.4.7 step 4: MEC un-halt, an MQD per compute ring, the MEC doorbell range (not Topaz or Tonga), CP_PQ_STATUS.DOORBELL_ENABLE, then
  // SET_RESOURCES and a MAP_QUEUES per ring on the KIQ and the KIQ ring test. `configs` holds one per assigned ring.
  [[nodiscard]] CpStatus start_compute(ArrayView<const CpRingConfig> configs);
  // The whole of 7.4.7 with the ring tests of step 5. On a failure the CP is halted and no ring takes submissions.
  [[nodiscard]] CpStatus start(const CpStartConfig& config);
  // 10.6 "Unmapping": an UNMAP_QUEUES (reset) per compute ring on the KIQ, then the KIQ ring test.
  [[nodiscard]] CpStatus unmap_compute();
  // CP_ME_CNTL ME / PFP / CE halt, 50 us, CP_MEC_CNTL = MEC_ME1_HALT | MEC_ME2_HALT, 50 us; no ring takes submissions.
  void halt();
  // 7.6 graphics block: fault and SQ interrupts off, the compute queues unmapped, RLC safe mode (`cg_pg_enabled`: some clock or power
  // gating feature is on), graphics and RLC idle waits, CP halt, RLC stop, safe mode left. Every step runs; the result is the first
  // failure (Timeout for an idle wait or the SERDES, or the unmapping's status). `for_reset`: the 15.6 step 3 form, without the idle
  // waits (the block is presumed hung).
  [[nodiscard]] CpStatus stop(const GfxConfig& gfx, bool cg_pg_enabled, bool for_reset = false);

  // 14.3: the end-of-pipe enables of the graphics ring and the compute rings' pipes.
  void set_end_of_pipe_interrupts(bool enable);
  // 7.4.8: privileged register, privileged instruction, ECC error and SQ interrupts.
  void set_fault_interrupts(bool enable);
  // Sources 181 (end of pipe: the ring of the ring ID takes its fence), 184 and 185 (privileged register / instruction: counted, the
  // ring ID kept for the recovery).
  [[nodiscard]] bool attach_interrupts(AmdPolarisIhSources& sources);
  void detach_interrupts(AmdPolarisIhSources& sources);
  void handle(const IhEntry& entry);
  uint64_t privileged_faults() const { return __atomic_load_n(&privileged_faults_, __ATOMIC_RELAXED); }
  uint32_t last_fault_ring() const { return __atomic_load_n(&last_fault_ring_, __ATOMIC_ACQUIRE); }
  // The ring of an IH ring ID (bits 1:0 pipe, 3:2 ME, 6:4 queue); null when no ring of this engine has it.
  AmdPolarisCpRing* ring_of(uint32_t ring_id);

 private:
  static void on_interrupt(void* context, const IhEntry& entry) { static_cast<AmdPolarisCp*>(context)->handle(entry); }
  void stop_rings();
  [[nodiscard]] CpStatus build_queue(AmdPolarisCpRing& ring, const CpRingConfig& config, Pm4Ring kind, const CpQueueId& id,
                                     uint32_t doorbell, bool kiq, bool high_priority);

  AmdPolarisAccess& access_;
  driver::IRegisterSpace* doorbells_;
  CpQueueAssignment queues_;
  AmdPolarisCpRing graphics_;
  AmdPolarisCpRing kiq_;
  AmdPolarisCpRing compute_[kMaxKernelComputeRings];
  IhHandler handler_{&AmdPolarisCp::on_interrupt, this};
  uint64_t privileged_faults_ = 0;
  uint32_t last_fault_ring_ = 0;
  bool restore_mqds_ = false;
};

}  // namespace hardware::amd_polaris
