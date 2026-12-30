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

// The command-submission device of a Navi 4x GPU (docs/Hardware/AMD/Navi4x.md 17, 10.1, 10.2, 9.4): what amd_core's CS ioctl
// (AmdCoreCsFile, DRM_AMDGPU_CS) needs of the device. It owns, once the engines run:
//
//   - the GFXHUB VMID manager of the graphics VMIDs 1..7 (8..15 belong to the compute processes, 9.x table), concurrent flushes;
//   - one amd_core scheduler per kernel graphics and compute ring, each over an AmdNavi4xJobRing that writes the GFX12 frame of 10.2
//     (the cleaner shader under isolation when the firmware has it, 8.1); job time-outs as the module gives them (10.6);
//   - the job store the CS files hand their jobs to;
//   - the ring lists of the INFO / CS ioctls: AMDGPU_HW_IP_GFX (the graphics ring) and AMDGPU_HW_IP_COMPUTE (the compute rings), on
//     hardware priority 0. The other IPs have no CS rings here (SDMA user submissions are user queues on GC 12; VCN and JPEG are
//     user-submission only, 17), so they list none and CS refuses them with EINVAL as amd_core does for an empty list.
//
// Across a suspend (15.5) the schedulers stay: suspend() lets the rings drain and stops emission, resume() completes the ring fences
// (the rings come back empty) and emits again, so queued jobs survive the sleep.
//
// run() is the schedulers' work (retire, emit, the time-out check); it is called by the device's scheduler thread, the end-of-pipe
// interrupt and the 500 ms fallback poll (10.6). Who calls it is the integration's: see the status file.
//
// Locking: each scheduler has its own lock; start() and stop() are called by the device with no submission running (bring-up, before
// teardown), the rest from any thread.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xJob.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

inline constexpr uint16_t kGraphicsVmidMask = 0x00FE;   // VMIDs 1..7
inline constexpr uint32_t kCsRingIdGfx = 0, kCsRingIdComputeFirst = 1;
inline constexpr uint32_t kMaxCsComputeRings = 8;
inline constexpr int kCsEio = -5;   // EIO: the device could not be woken for a submission

// What the submission device asks of the rest of the device.
class IAmdNavi4xCsHost {
 public:
  virtual bool host_accel_working() = 0;
  virtual bool host_ras_fatal() = 0;
  virtual bool host_sriov_vf() = 0;
  virtual uint32_t host_gpu_resets() = 0;
  virtual uint32_t host_vram_lost() = 0;
  [[nodiscard]] virtual int host_runtime_resume() = 0;
  virtual void host_runtime_put() = 0;

 protected:
  constexpr IAmdNavi4xCsHost() = default;
  ~IAmdNavi4xCsHost() = default;
};

struct CsDeviceConfig {
  bool cleaner_shader = false;      // FeatureGates::cleaner_shader
  bool enforce_isolation = false;   // the isolation module option for partition 0
  amd_core::JobTimeouts timeouts;   // 10.6 (0: the default 2 s, negative: none)
  amd_core::ISchedulerTimeout* timeout = nullptr;   // the recovery handler (null: a hung ring kills its scheduler with ENODEV)
};

// 9.2 / 17: the video-memory alignment of a buffer created with the GFX12 DCC flag (bit 16), from the number of texture channel
// caches `t` (the discovery table's gc_num_tccs): (t / 4 when t is a power of two, else t rounded up to a power of two) x t KiB.
// Empty for t = 0 or above 1024 (no such part; the product would not be a sane alignment).
[[nodiscard]] Optional<uint64_t> gfx12_dcc_alignment(uint32_t texture_channel_caches);

enum class CsDeviceStatus : uint8_t { kOk, kNoMemory, kBadConfig, kNotReady };

class AmdNavi4xCsDevice final : public amd_core::IAmdCsDevice, private IAmdNavi4xJobDevice {
 public:
  AmdNavi4xCsDevice(allocators::IAllocator& allocator, AmdNavi4xMmio& mmio, AmdNavi4xTlb& tlb, driver::ITimeSource& time,
                    IAmdNavi4xCsHost& host);
  ~AmdNavi4xCsDevice();
  AmdNavi4xCsDevice(const AmdNavi4xCsDevice&) = delete;
  AmdNavi4xCsDevice& operator=(const AmdNavi4xCsDevice&) = delete;

  // The rings are up and tested: one scheduler each (the graphics ring may be null, compute rings at most kMaxCsComputeRings). Nothing
  // is kept on failure.
  [[nodiscard]] CsDeviceStatus start(AmdNavi4xCpRing* gfx, ArrayView<AmdNavi4xCpRing* const> compute, const CsDeviceConfig& config);
  // Before the rings stop: every job in flight and queued finishes with ENODEV (the device is going), then the schedulers go.
  void stop();
  bool started() const { return started_; }
  // 15.5 suspend: the schedulers run until nothing is in flight (at most `wait_us`), then stop emitting; queued jobs stay queued. A
  // job still in flight when the time is up is completed by resume() (cancelled: the rings come back empty).
  void suspend(uint64_t wait_us);
  // After the rings are back: the ring fences completed, anything left in flight cancelled, emission resumes.
  void resume();
  bool suspended() const { return suspended_; }

  amd_core::AmdCoreCsJobs& jobs() { return jobs_; }
  amd_core::AmdCoreVmidManager& gfx_vmids() { return vmids_; }
  // The schedulers' work: retire and emit on every ring, then the time-out check.
  void run();
  uint32_t scheduler_count() const { return count_; }
  amd_core::AmdCoreScheduler* scheduler(uint32_t index) const;
  AmdNavi4xJobRing* job_ring(uint32_t index) const;

  // IAmdCsDevice.
  ArrayView<const amd_core::AmdCsRing> rings(uint32_t hw_ip, uint32_t hw_priority) override;
  amd_core::AmdCoreVmidManager* vmids(uint32_t hub) override { return hub == 0 ? &vmids_ : nullptr; }
  bool accel_working() override { return started_ && host_.host_accel_working(); }
  bool ras_fatal() override { return host_.host_ras_fatal(); }
  bool sriov_vf() override { return host_.host_sriov_vf(); }
  bool ce_submissions_allowed() override { return false; }   // GC 12 has no constant engine
  bool concurrent_flush() override { return true; }
  [[nodiscard]] int runtime_resume() override { return host_.host_runtime_resume(); }
  void runtime_put() override { host_.host_runtime_put(); }
  driver::ITimeSource& time() override { return time_; }

 private:
  uint32_t gpu_reset_counter() override { return host_.host_gpu_resets(); }
  uint32_t vram_lost_counter() override { return host_.host_vram_lost(); }
  [[nodiscard]] bool add(AmdNavi4xCpRing& ring, uint32_t id, const JobRingConfig& config, const amd_core::AmdCoreScheduler::Config& sched);

  allocators::IAllocator& allocator_;
  AmdNavi4xMmio& mmio_;
  AmdNavi4xTlb& tlb_;
  driver::ITimeSource& time_;
  IAmdNavi4xCsHost& host_;
  amd_core::AmdCoreVmidManager vmids_;
  amd_core::AmdCoreCsJobs jobs_;
  CsDeviceConfig config_;
  // Rings first, then schedulers over them; schedulers go first.
  UniquePointer<AmdNavi4xJobRing> job_rings_[1 + kMaxCsComputeRings];
  UniquePointer<amd_core::AmdCoreScheduler> schedulers_[1 + kMaxCsComputeRings];
  amd_core::AmdCsRing gfx_list_[1] = {};
  amd_core::AmdCsRing compute_list_[kMaxCsComputeRings] = {};
  uint32_t gfx_count_ = 0, compute_count_ = 0, count_ = 0;
  bool started_ = false, suspended_ = false;
};

}  // namespace hardware::amd_navi4x
