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

// The IGcInitHost of the GC init (Navi3x.md 7.3 steps 8 and 14.5 to 14.7) over the parts of this unit and AmdCore's rings and KIQ:
//
//   - start_kiq() (14.5): with the MES KIQ, the MES pipes enabled (7.5 step 2, or the direct load of step 1 first), the KIQ pipe's own
//     queue (ME 3, pipe 1, queue 0, doorbell 0x00C) built as a MES-pipe MQD and programmed into its HQD (7.5 step 3), and the KIQ entry
//     of RLC_CP_SCHEDULERS (step 4). Without it, the legacy KIQ: a kernel compute MQD on ME 1 (doorbell 0x000), its HQD, scheduler0.
//     The KIQ ring is initialised first, so its write-back slots become the MQD's read-pointer report and write-pointer poll addresses.
//   - map_kernel_queues() (14.6, 10.3 / 10.4): each kernel ring initialised, its gfx or compute MQD built from the ring (base, size,
//     write-back slots, doorbell of 4.1, priority of 10.3), then SET_RESOURCES and MAP_QUEUES on the KIQ ring. At this point the MES
//     scheduler does not run yet (it starts in the MES step, 7.1 step 10), so the GC step always maps through the KIQ. Once mapped, the gfx
//     rings start with the clear state of 11.2 (CP_MAX_CONTEXT / CP_DEVICE_ID and the whole buffer on gfx ring 0, CLEAR_STATE 0 on ring
//     1), as the kernel does when its gfx queues start; the rings must be large enough for clear_state_words() plus padding.
//   - test_rings() (14.7, 10.6): the register ring test on the KIQ ring and on every kernel ring; a ring that fails is marked not ready
//     and the step fails.
//   - load_smu_firmware() (step 8): the SMU block's work (FirmwarePspSmu), through ISmuFirmwareStart.
//   - undo: stop_kiq() halts the MES pipes and clears the KIQ scheduler entry (MES KIQ), or dequeues the legacy KIQ's HQD and clears
//     scheduler0; unmap_kernel_queues() sends UNMAP_QUEUES (preempt) for each mapped ring in reverse order and marks the rings not ready.
//
// Not thread-safe: the device's bring-up thread runs the GC init (AmdNavi3xGc's rule). The KIQ object locks its own ring.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcSteps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xQueues.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSubmit.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

enum class GcHostStatus : uint8_t {
  kOk,
  kBadConfig,    // a missing object, a KIQ slot the chip lacks or that a kernel ring uses, a ring of the wrong type
  kRing,         // a ring could not be initialised (no write-back slot)
  kMqd,          // an MQD could not be built (see mqd_error)
  kLoad,         // a register step failed: the MES enable or direct load, the HQD programming (see load_error)
  kMap,          // SET_RESOURCES / MAP_QUEUES failed on the KIQ (see queue_status)
  kRingTest,     // a ring test failed (see failed_ring, submit_status)
  kClearState,   // the 11.2 clear state did not fit a gfx ring (see submit_status); the queues are unmapped again
  kNoSmu,        // step 8 was planned but no SMU firmware loader was given
  kSmu,          // the SMU firmware load failed
  kReset,        // a per-queue reset of 15.4 failed, the pipe reset as well (see power_status)
};
const char* gc_host_status_name(GcHostStatus status);

// 7.3 step 8: the SMU block loads its firmware (FirmwarePspSmu's SMU loader).
class ISmuFirmwareStart {
 public:
  [[nodiscard]] virtual bool load_smu_firmware() = 0;

 protected:
  constexpr ISmuFirmwareStart() = default;
  ~ISmuFirmwareStart() = default;
};

// 7.5 step 1, direct load only: the GPU addresses of each MES pipe's instruction and data images (pipe 0 scheduler, pipe 1 KIQ).
struct MesDirectImages {
  uint64_t code[2] = {};
  uint64_t data[2] = {};
};

struct GcHostKiq {
  amd_core::AmdCoreRing* ring = nullptr;     // the KIQ ring (type kKiq), its doorbell the 4.1 KIQ slot
  amd_core::AmdCoreKiq* kiq = nullptr;       // AmdCore's KIQ over that ring
  ArrayView<uint32_t> mqd;                   // CPU view of the KIQ MQD (at least mqd::compute::kDwords)
  uint64_t mqd_gpu = 0;
  uint64_t eop_gpu = 0;                      // 256-byte aligned, kComputeEopBytes
  // MES KIQ (7.5): the pipes' start addresses (mes_uc_start_addr of each pipe's header), the optional event log, the direct-load images.
  MesPipeStart scheduler, kiq_pipe;
  const MesEventLog* event_log = nullptr;
  const MesDirectImages* direct = nullptr;   // non-null: the direct load of 7.5 step 1 replaces the enable
  // Legacy KIQ on ME 1: the pipe and queue it takes (not given by Navi3x.md; see the status file).
  uint32_t legacy_pipe = 0, legacy_queue = 0;
};

// One kernel ring and what its MQD needs beside the ring.
struct GcHostRing {
  amd_core::AmdCoreRing* ring = nullptr;     // type kGfx or kCompute; its doorbell slot is slot.doorbell_index's 32-bit slot
  KernelQueueSlot slot;                      // from kernel_queue_topology()
  ArrayView<uint32_t> mqd;                   // CPU view of the ring's MQD
  uint64_t mqd_gpu = 0;
  uint64_t eop_gpu = 0;                      // compute rings: 256-byte aligned, kComputeEopBytes
  bool tmz = false;
};

struct GcHostConfig {
  const ChipInfo* chip = nullptr;
  bool mes_kiq = true;
  GcHostKiq kiq;
  ArrayView<const GcHostRing> rings;
  uint64_t cleaner_shader_gpu = 0;           // SET_RESOURCES (256-byte aligned, 0 for none)
  uint64_t ring_test_timeout_us = kUsecTimeoutUs;
  ISmuFirmwareStart* smu = nullptr;          // null when the plan has no step 8
  bool rs64 = true;                          // the CP firmware is RS64 (the compute pipe reset of 15.4 differs for F32)
};

class AmdNavi3xGcHost final : public IGcInitHost {
 public:
  // At most this many kernel rings (two gfx, eight compute).
  static constexpr uint32_t kMaxRings = kMaxKernelGfxRings + kMaxKernelComputeRings;

  AmdNavi3xGcHost(AmdNavi3xGc& gc, driver::ITimeSource& time, const GcHostConfig& config) : gc_(gc), time_(time), config_(config) {}

  [[nodiscard]] bool load_smu_firmware() override;
  [[nodiscard]] bool start_kiq() override;
  void stop_kiq() override;
  [[nodiscard]] bool map_kernel_queues() override;
  void unmap_kernel_queues() override;
  [[nodiscard]] bool test_rings() override;

  // 15.4 per-queue reset (MMIO path) of mapped kernel ring `i`, then the ring programmed again (AmdgpuCore.md 15.2 level 2): gfx: the
  // queue's CP_VMID_RESET under safe mode and the CP index mutex, and when that fails the gfx pipe reset; compute: the dequeue with
  // SPI_COMPUTE_QUEUE_RESET, and when that fails the compute pipe reset (RS64 or F32). After a pipe reset every other mapped kernel ring of
  // that pipe is preempted (UNMAP_QUEUES on the KIQ) and programmed again too. Programming a ring again: the ring emptied (its write-back
  // slots taken again, which must give the same fence slot), its MQD built afresh, one MAP_QUEUES on the KIQ, the 11.2 clear state on a
  // gfx ring, the ring test. `*affected` gets a bit per kernel ring programmed again (bit i for ring i). A ring that could not be
  // programmed again stays not ready; kReset when no reset worked.
  [[nodiscard]] bool reset_ring(uint32_t i, uint32_t* affected);
  // After a GFX soft reset (15.4 steps 1 to 9) the hardware queues and the KIQ are gone: the host forgets them without sending a packet
  // (the 7.3 step 14 list then starts them again) and marks every ring not ready.
  void forget_after_reset();
  PowerStatus power_status() const { return power_status_; }

  // The reason of the last failure (kOk after a success) and its detail.
  GcHostStatus status() const { return status_; }
  MqdError mqd_error() const { return mqd_error_; }
  LoadError load_error() const { return load_error_; }
  QueueStatus queue_status() const { return queue_status_; }
  SubmitStatus submit_status() const { return submit_status_; }
  // The ring whose test failed: 0 the KIQ, i + 1 kernel ring i; 0xFFFFFFFF none.
  uint32_t failed_ring() const { return failed_ring_; }
  bool kiq_running() const { return kiq_running_; }
  uint32_t mapped() const { return mapped_; }

 private:
  [[nodiscard]] bool fail(GcHostStatus status);
  [[nodiscard]] bool check_config() const;
  [[nodiscard]] bool build_kiq_mqd();
  [[nodiscard]] bool build_ring_mqd(const GcHostRing& r);
  [[nodiscard]] bool start_gfx_rings();
  [[nodiscard]] bool reprogram_ring(uint32_t i);

  AmdNavi3xGc& gc_;
  driver::ITimeSource& time_;
  const GcHostConfig& config_;
  GcHostStatus status_ = GcHostStatus::kOk;
  MqdError mqd_error_ = MqdError::None;
  LoadError load_error_ = LoadError::None;
  QueueStatus queue_status_ = QueueStatus::kOk;
  SubmitStatus submit_status_ = SubmitStatus::kOk;
  PowerStatus power_status_ = PowerStatus::kOk;
  uint32_t failed_ring_ = 0xFFFFFFFFu;
  uint32_t mapped_ = 0;
  bool kiq_running_ = false;
};

}  // namespace hardware::amd_navi3x
