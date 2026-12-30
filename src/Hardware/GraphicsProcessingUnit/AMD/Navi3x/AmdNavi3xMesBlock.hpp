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

// The MES block of the GC 11 bring-up (Navi3x.md 7.1 step 10, 7.5 for the scheduler pipe 0, 10.2) as amd_core::IAmdBlock for AmdCore's
// sequencer, after the GC block (whose KIQ maps the scheduler queue) and the SDMA block:
//
//   - sw_init (after the GC block's software init): one GTT buffer with the scheduler pipe's ring (AmdgpuCore.md 10.1 with 1024 dwords
//     per submission and the MES ring's 8 submissions: 32 KiB), its MQD page, its 2048-byte EOP buffer, the zeroed scheduler-context page
//     and the query-status fence page of SET_HW_RESOURCES, the resource page of SET_HW_RESOURCES_1 (with the 128-page MES info area after
//     it on a VF), and the optional event log; the event log is handed to the GC block for the MES KIQ's pipe enable.
//   - hw_init (the GC block runs, so a KIQ is up): the ring and its fence timeline over the device's write-back page, AmdCoreMes on it;
//     then 7.5 for pipe 0: with the legacy KIQ the pipe is enabled here (step 2; with the MES KIQ the GC step enabled both pipes, 7.3
//     step 14.5); step 3, the pipe's queue (ME 3, pipe 0, queue 0, doorbell 0x00B) built as a MES-pipe MQD and mapped with the KIQ's
//     MAP_QUEUES (ME 2, engine select 5; 10.4); step 6, the version word read with (ME 3, pipe 0) selected; step 5, SET_HW_RESOURCES with
//     the GC 11 values (the GC block's kernel queue topology, discovery's segment bases, the aggregated doorbells), SET_HW_RESOURCES_1
//     when the firmware is new enough, QUERY_MES_STATUS, and the context array sizes when the firmware keeps the contexts. The kernel
//     queues were mapped through the KIQ by the GC step, so nothing is mapped through the MES afterwards (step 5, last sentence).
//   - suspend and hw_fini: the scheduler queue unmapped with the KIQ's UNMAP_QUEUES (preempt, engine select 5), with the legacy KIQ the
//     MES pipe halted (with the MES KIQ the GC block halts both pipes when it stops its KIQ), the ring, timeline and AmdCoreMes destroyed
//     (their write-back slots given back); resume: built and started again, the scheduler-context page zeroed again.
//   - sw_fini: the memory given back.
//
// The MES aggregated-doorbell page (10.2) is not placed by Navi3x.md: the unit takes the 4 KiB doorbell page at 32-bit slot 0x800 (BAR
// byte 0x2000), past the kernel's assignment of 4.1 (status file); it must lie inside the doorbell BAR.
//
// Only the PSP load type: the direct load of 7.5 step 1 is a debug path (as in the GC block). The MES has no clock or power gating of
// its own in 15.3.
//
// Not thread-safe: the device's bring-up thread runs the block. AmdCoreMes locks its own ring; once running, mes() may be used from any
// thread that may sleep.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xQueues.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

enum class MesBlockStatus : uint8_t {
  kOk,
  kBadConfig,     // no chip, doorbell BAR or GC segment bases; an SDMA count other than 1 or 2; no MES 11 for the GC version; a doorbell
                  // page outside the BAR; an event log that is not a multiple of 4 bytes or larger than 1 GiB
  kNotReady,      // a stage ran out of order (sw_init before the GC block's, hw_init before sw_init, resume without a hardware init)
  kNoGc,          // the GC block does not run (no KIQ to map the scheduler queue with)
  kMemory,        // the GTT memory could not be allocated (memory_status)
  kNoWriteback,   // no write-back page, or no free slot in it for the ring
  kNoObject,      // an object of the block could not be allocated
  kEnable,        // the scheduler pipe could not be enabled (legacy KIQ, load_error)
  kMqd,           // the MQD could not be built (mqd_error)
  kMap,           // the KIQ's MAP_QUEUES failed (queue_status)
  kResources,     // the SET_HW_RESOURCES contents were refused (queue_status)
  kScheduler,     // a frame of 7.5 step 5 failed (queue_status, scheduler_state().mes_status)
};
const char* mes_block_status_name(MesBlockStatus status);

// The first 32-bit doorbell slot of the MES aggregated-doorbell page (header, status file).
inline constexpr uint32_t kMesDoorbellPageSlot = 0x800;
inline constexpr uint32_t kMesEventLogMaxBytes = 1u << 30;

struct MesBlockConfig {
  const ChipInfo* chip = nullptr;
  IpVersion gc;                                  // the discovery GC version (MES generation)
  uint32_t sdma_instances = 2;                   // the SDMA HQD masks of SET_HW_RESOURCES
  ArrayView<const uint32_t> gc_bases, mmhub_bases, osssys_bases;   // segment bases from IP discovery
  uint32_t doorbell_page_slot = kMesDoorbellPageSlot;
  uint32_t event_log_bytes = 0;                  // the MES event log (7.5 step 2.1, SET_HW_RESOURCES); 0: off
  bool firmware_contexts = false;                // use_rs64mem_for_proc_gang_ctx (the firmware keeps process and gang contexts)
  bool limit_single_process = false;             // process isolation enforced
  bool sriov = false;                            // a VF: the MES info area, the VF command time-out
  bool emulation = false;                        // the emulation time-out (x 100)
  // 16.5 `amdgpu_user_queue` = 2 (user queues only): the kernel keeps no VMID for its own contexts, so VMIDs 1 to 15 of both hubs go to
  // the MES in SET_HW_RESOURCES (9.1 "VMIDs"); otherwise it keeps 0 to 7 (kKernelVmidMask).
  bool kernel_queues_disabled = false;
  driver::IRegisterSpace* doorbells = nullptr;   // BAR 2
};

class AmdNavi3xMesBlock final : public amd_core::IAmdBlock {
 public:
  // `gc_block` the GC block of the same list (its GC register access, KIQ, kernel queue topology, MES start address); all outlive this.
  AmdNavi3xMesBlock(AmdNavi3xGcBlock& gc_block, amd_core::AmdCoreMmio& mmio, AmdNavi3xMemory& memory, IIhWritebackSource& writeback,
                    driver::ITimeSource& time, allocators::IAllocator& allocator, const MesBlockConfig& config);
  ~AmdNavi3xMesBlock();
  AmdNavi3xMesBlock(const AmdNavi3xMesBlock&) = delete;
  AmdNavi3xMesBlock& operator=(const AmdNavi3xMesBlock&) = delete;

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kMes; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }
  void set_clock_gating(bool) override {}
  void set_power_gating(bool) override {}
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  MesBlockStatus status() const { return status_; }
  MemoryStatus memory_status() const { return memory_status_; }
  LoadError load_error() const { return load_error_; }
  MqdError mqd_error() const { return mqd_error_; }
  QueueStatus queue_status() const { return queue_status_; }
  const MesSchedulerState& scheduler_state() const { return scheduler_; }
  bool running() const { return running_; }

  // The scheduler pipe (null before the hardware init and while suspended), its version word and the frame contents it was started with.
  amd_core::AmdCoreMes* mes() { return mes_.get(); }
  amd_core::AmdCoreRing* ring() { return ring_.get(); }
  uint32_t version_word() const { return version_word_; }
  // CP_MES_GP3_LO of the MES KIQ pipe (pipe 1), read with the scheduler's word; 0 when the GC block runs the legacy KIQ.
  uint32_t kiq_version_word() const { return kiq_version_word_; }
  const amd_core::MesHwResources& hw_resources() const { return resources_; }
  // The memory sw_init laid out (empty before it and after sw_fini).
  const GttBuffer& memory() const { return memory_buffer_; }
  ArrayView<uint32_t> ring_memory() const;
  ArrayView<uint32_t> mqd() const;
  uint64_t mqd_gpu() const { return memory_buffer_.valid() ? memory_buffer_.gpu + layout_.mqd : 0; }
  uint64_t eop_gpu() const { return memory_buffer_.valid() ? memory_buffer_.gpu + layout_.eop : 0; }
  uint64_t scheduler_context_gpu() const { return memory_buffer_.valid() ? memory_buffer_.gpu + layout_.context : 0; }
  uint64_t query_fence_gpu() const { return memory_buffer_.valid() ? memory_buffer_.gpu + layout_.query_fence : 0; }
  uint64_t resource_page_gpu() const { return memory_buffer_.valid() ? memory_buffer_.gpu + layout_.resource : 0; }
  const MesEventLog& event_log() const { return event_log_; }

 private:
  struct Layout {
    uint64_t ring = 0, ring_bytes = 0;
    uint64_t mqd = 0, eop = 0, context = 0, query_fence = 0, resource = 0, resource_bytes = 0, event_log = 0;
    uint64_t total = 0;
  };

  [[nodiscard]] bool fail(MesBlockStatus status) {
    status_ = status;
    return false;
  }
  [[nodiscard]] bool check_config() const;
  [[nodiscard]] bool plan_layout(Layout* out) const;
  [[nodiscard]] bool view(uint64_t offset, uint64_t bytes, ArrayView<uint32_t>* out) const;
  [[nodiscard]] bool build_objects();
  void destroy_objects();
  [[nodiscard]] bool build_mqd();
  [[nodiscard]] bool start();
  void stop();
  void release_memory();

  AmdNavi3xGcBlock& gc_block_;
  amd_core::AmdCoreMmio& mmio_;
  AmdNavi3xMemory& memory_;
  IIhWritebackSource& writeback_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  const MesBlockConfig& config_;

  Layout layout_;
  GttBuffer memory_buffer_;
  MesEventLog event_log_;
  UniquePointer<amd_core::AmdCoreRing> ring_;
  UniquePointer<amd_core::AmdCoreFences> fences_;
  UniquePointer<amd_core::AmdCoreMes> mes_;
  amd_core::MesHwResources resources_;
  MesSchedulerState scheduler_;
  uint32_t version_word_ = 0;
  uint32_t kiq_version_word_ = 0;
  bool pipe_enabled_ = false;   // this block enabled pipe 0 (legacy KIQ)
  bool mapped_ = false;         // the scheduler queue is mapped through the KIQ
  bool sw_done_ = false;
  bool hw_done_ = false;
  bool running_ = false;
  MesBlockStatus status_ = MesBlockStatus::kOk;
  MemoryStatus memory_status_ = MemoryStatus::kOk;
  LoadError load_error_ = LoadError::None;
  MqdError mqd_error_ = MqdError::None;
  QueueStatus queue_status_ = QueueStatus::kOk;
};

}  // namespace hardware::amd_navi3x
