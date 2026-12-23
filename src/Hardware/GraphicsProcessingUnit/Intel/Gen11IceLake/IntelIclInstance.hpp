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

// The driver instance of a Gen11 GPU (DriverArchitecture.md 3.14, 4.1; docs/Hardware/Intel/Gen11IceLake.md 4, 7.1, 14.1): takes the PCI
// function (identification, BAR 0 and BAR 2 sized and mapped, memory decoding and bus mastering, the DMA claim), the one MSI vector
// (allocate_message_line(), programmed through the capability; polling when there is none), then runs IntelIclGt. It offers probe()
// (identification and stolen memory; the temperature is unavailable, status file K4). display(), graphics_device() and shader_backend()
// are not offered yet (checklist M9 and R3): the GT runs and accepts kernel requests, nothing above uses it.
//
// start() that fails leaves the function as it found it: the interrupt line detached and MSI off, the command register restored, the
// DMA claim given back, everything freed. status() names the step.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_icl {

inline constexpr uint64_t kSuspendDrainUs = 500'000;

class IntelIclInstance;

// probe() (4.1): what the pool shows for the adapter.
class IntelIclProbe final : public IGpuProbe {
 public:
  explicit IntelIclProbe(IntelIclInstance& owner) : owner_(owner) {}
  const char* name() const override;
  const char* status() const override;
  // The instance started the GT already: true while it runs.
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override;
  // Integrated: the stolen memory the firmware set aside (4).
  uint64_t vram_bytes() const override;
  // 15.6: the layout of the package temperature in the MCHBAR mirror (0x145978) is not in the document: unavailable (-1).
  int32_t temperature_millicelsius() override { return -1; }

 private:
  IntelIclInstance& owner_;
};

class IntelIclInstance final : public driver::IDriverInstance {
 public:
  explicit IntelIclInstance(const driver::DriverBindContext& context) : context_(context), probe_(*this) {}
  ~IntelIclInstance() { stop(); }
  IntelIclInstance(const IntelIclInstance&) = delete;
  IntelIclInstance& operator=(const IntelIclInstance&) = delete;

  const char* name() const override;
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return gt_ && gt_->running() ? &probe_ : nullptr; }

  // The running GT (null before start() and after stop()), for the layers above and for tests.
  IntelIclGt* gt() { return gt_.get(); }
  const IclDevice& device() const { return device_; }
  bool message_interrupts() const { return line_attached_; }
  // Options for the GT (tests shorten the timeouts); read by start().
  IclGtOptions& options() { return options_; }
  // The core the MSI message goes to (its interrupt-message id); read by start(). Unset: the boot core (kernel::core_hardware_id(0)).
  void set_message_destination(uint64_t hardware_id) { destination_ = Optional<uint64_t>(hardware_id); }

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool attach_interrupt();
  void detach_interrupt();
  void release_function();

  driver::DriverBindContext context_;
  IntelIclProbe probe_;
  IclDevice device_;
  IclGtOptions options_;
  const char* status_ = "not started";
  IntelIclPciConfig config_;
  driver::MmioRegisterSpace mmio_storage_, gtt_storage_;
  uint64_t bar0_ = 0;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false;
  bool dma_claimed_ = false;
  Optional<uint64_t> destination_;
  Optional<IntelIclMsi> msi_;
  bool line_attached_ = false;
  uint32_t line_ = 0;
  UniquePointer<IntelIclGt> gt_;
};

// The status text of a start that failed at `step` of the GT.
const char* gt_failure_text(IclGtStep step);

void register_intel_icl(driver::DriverRegistry& registry);

}  // namespace hardware::intel_icl
