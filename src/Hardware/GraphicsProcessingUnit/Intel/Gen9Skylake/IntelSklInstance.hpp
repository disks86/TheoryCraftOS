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

// The driver instance of a Gen9 GPU (docs/Hardware/DriverArchitecture.md 3.14 and 4.1; docs/Hardware/Intel/Gen9Skylake.md 4, 7.1,
// 7.5, 15.8, 17):
//
//   start()    the identity from the configuration space (1.1, 1.2); a GVT-g vGPU (15.8: the PVINFO page at 0x78000) runs in guest
//              mode (IntelSklGt with the PVINFO fields; refused without full PPGTT or status-buffer emulation, rule 2);
//              BAR 0 sized (64-bit, 16 MiB) and BAR 2 (the aperture, optional); memory decoding and bus mastering on (4 step 1); BAR 0
//              mapped through driver_register_space(); the function's DMA claimed; the firmware framebuffer's GGTT range found from the
//              enabled primary planes (DisplaySkylakeAndLater.md: PLANE_CTL, PLANE_STRIDE, PLANE_SIZE, PLANE_SURF) and kept; then
//              IntelSklGt (7.1) with one MSI vector (IntelSklMsi), or polling where there is none.
//   suspend()  / resume()  7.5 through IntelSklGt.
//   stop()     the GT stopped, MSI off, the command word restored, the DMA claim given back.
//   probe()    identification: the marketing name, the status, the stolen memory size; no temperature (15.1: the GT has no thermal sensor
//              interface).
//   i915()     the device facts of section 17 for the uAPI (IntelSklI915), once running; as a guest with the fence count of the
//              PVINFO page and without preemption or semaphores (15.8 rules 4 and 5).
//
// display(), graphics_device(), shader_backend() and video_codec() are not offered (status file K1, J11, K2).
//
// A start() that fails leaves the function as it found it (status() names the step); the instance is then destroyed by the host.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklI915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_skl {

// The GGTT range the firmware's display scans out of: the union of the enabled primary planes of pipes A to C (PLANE_SURF bits 31:12,
// stride in 64-byte units for linear, 512 for X tiling and 128 for Y tiling, times the plane height), rounded out to pages. False when
// no plane is enabled.
[[nodiscard]] bool firmware_framebuffer(driver::IRegisterSpace& bar0, uint64_t* start, uint64_t* bytes);

class IntelSklInstance;

class IntelSklProbe final : public IGpuProbe {
 public:
  explicit IntelSklProbe(IntelSklInstance& owner) : owner_(owner) {}
  const char* name() const override;
  const char* status() const override;
  // The instance started the GT already: true while it runs.
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override;
  // Integrated: the stolen memory the firmware set aside (4).
  uint64_t vram_bytes() const override;
  // 15.1: "There is no GT-side thermal sensor interface": unknown.
  int32_t temperature_millicelsius() override { return -1; }

 private:
  IntelSklInstance& owner_;
};

class IntelSklInstance final : public driver::IDriverInstance {
 public:
  explicit IntelSklInstance(const driver::DriverBindContext& context) : context_(context), probe_(*this) {}
  ~IntelSklInstance() { stop(); }
  IntelSklInstance(const IntelSklInstance&) = delete;
  IntelSklInstance& operator=(const IntelSklInstance&) = delete;

  const char* name() const override;
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return gt_ && gt_->running() ? &probe_ : nullptr; }

  IntelSklGt* gt() { return gt_.get(); }
  // Why the last start() of the GT failed (kept after the GT is gone).
  SklGtStep failed_step() const { return failed_step_; }
  intel_mem::GtStep failed_mem_step() const { return failed_mem_step_; }
  intel_mem::MemStatus failed_status() const { return failed_status_; }
  const IntelSklIdentity& identity() const { return identity_; }
  // 15.8: the PVINFO page when the device is a vGPU (read by start()).
  bool vgpu() const { return vgpu_; }
  const IntelSklVgpuInfo& vgpu_info() const { return vgpu_info_; }
  // Section 17: the i915 facts, valid while running (null otherwise).
  const intel_mem::I915DeviceFacts* i915() const { return facts_ ? facts_.get() : nullptr; }
  // Options for the GT (tests shorten the timeouts); read by start().
  IntelSklGtOptions& options() { return options_; }
  // The core the MSI message goes to (its interrupt-message id). Unset: the boot core.
  void set_message_destination(uint64_t hardware_id) { destination_ = Optional<uint64_t>(hardware_id); }
  // The RAM figures the region query reports (the memory manager's); read by start().
  void set_system_memory(uint64_t bytes, uint64_t free_bytes) {
    system_bytes_ = bytes;
    system_free_ = free_bytes;
  }

 private:
  [[nodiscard]] bool fail(const char* status);
  const char* running_text() const;
  void release_function();

  driver::DriverBindContext context_;
  IntelSklProbe probe_;
  IntelSklIdentity identity_;
  IntelSklGtOptions options_;
  const char* status_ = "not started";
  Optional<IntelSklConfigSpace> config_;
  Optional<IntelSklPciFunction> function_;
  Optional<IntelSklMsi> msi_;
  Optional<uint64_t> destination_;
  driver::MmioRegisterSpace mmio_storage_;
  bool dma_claimed_ = false;
  bool vgpu_ = false;
  IntelSklVgpuInfo vgpu_info_;
  uint64_t system_bytes_ = 0, system_free_ = 0;
  SklGtStep failed_step_ = SklGtStep::None;
  intel_mem::GtStep failed_mem_step_ = intel_mem::GtStep::None;
  intel_mem::MemStatus failed_status_ = intel_mem::MemStatus::Ok;
  UniquePointer<IntelSklGt> gt_;
  UniquePointer<intel_mem::I915DeviceFacts> facts_;
};

// The status text of a start that failed at `step` of the GT.
const char* gt_failure_text(SklGtStep step);

void register_intel_skl(driver::DriverRegistry& registry);

}  // namespace hardware::intel_skl
