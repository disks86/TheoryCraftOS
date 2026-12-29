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
// (allocate_message_line(), programmed through the capability; polling when there is none), then runs IntelIclGt and, after it, the
// display (IntelIclDisplay, 7.1 step 14). It offers probe() (identification and stolen memory; the temperature is unavailable, status
// file K4), display() and panel() when the display shows a picture. A display that cannot start leaves the GT running (status()
// says why). shader_backend() is the ExecutionUnitIsa unit's EU compiler for this device (Gen11, the platform and stepping: Ice Lake, or
// Elkhart Lake for Elkhart and Jasper Lake, whose EUs the ISA document treats as one), offered while the GT runs. graphics_device() is
// the 3D device on the render engine (IntelIclGraphicsDevice, built on that compiler), offered while the GT runs; it presents through
// display() as it is at the time. A 3D device that cannot be made leaves the GT running (status() says so).
//
// Suspend: the display first, then the GT; resume in the reverse order. stop(): the display, the interrupt line, then the GT.
//
// start() that fails leaves the function as it found it: the interrupt line detached and MSI off, the command register restored, the
// DMA claim given back, everything freed. status() names the step.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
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
  explicit IntelIclInstance(const driver::DriverBindContext& context) : context_(context), probe_(*this) { set_status("not started"); }
  ~IntelIclInstance() { stop(); }
  IntelIclInstance(const IntelIclInstance&) = delete;
  IntelIclInstance& operator=(const IntelIclInstance&) = delete;

  const char* name() const override;
  const char* status() const override { return status_text_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return gt_ && gt_->running() ? &probe_ : nullptr; }
  IGraphicsProcessingUnit* display() override { return display_ ? display_->display() : nullptr; }
  IPanelOutput* panel() override { return display_ ? display_->panel() : nullptr; }
  gpu::IShaderBackend* shader_backend() override { return shader_.has_value() ? &*shader_ : nullptr; }
  graphics::IGraphicsDevice* graphics_device() override { return gt_ && gt_->running() && graphics_ ? graphics_.get() : nullptr; }

  // Without a message interrupt nothing runs the interrupts' thread half by itself: the GT's poll (and through it the display's
  // interrupts). Wait loops call it already; a caller that waits for nothing (hot-plug) calls this.
  void poll() {
    if (gt_) gt_->poll();
  }

  // The running GT (null before start() and after stop()), for the layers above and for tests.
  IntelIclGt* gt() { return gt_.get(); }
  // The display (null before start() and after stop()); it may be there without running (display_step()).
  IntelIclDisplay* display_unit() { return display_.get(); }
  IclDisplayStep display_step() const { return display_ ? display_->step() : IclDisplayStep::None; }
  const IclDevice& device() const { return device_; }
  bool message_interrupts() const { return line_attached_; }
  // Options for the GT (tests shorten the timeouts); read by start().
  IclGtOptions& options() { return options_; }
  IclDisplayOptions& display_options() { return display_options_; }
  // The core the MSI message goes to (its interrupt-message id); read by start(). Unset: the boot core (kernel::core_hardware_id(0)).
  void set_message_destination(uint64_t hardware_id) { destination_ = Optional<uint64_t>(hardware_id); }

 private:
  [[nodiscard]] bool fail(const char* status);
  void set_status(const char* text);
  void running_status();
  void start_display();
  void start_graphics();
  [[nodiscard]] bool attach_interrupt();
  void detach_interrupt();
  void release_function();

  driver::DriverBindContext context_;
  IntelIclProbe probe_;
  IclDevice device_;
  IclGtOptions options_;
  IclDisplayOptions display_options_;
  FixedString<160> status_text_;
  IntelIclPciConfig config_;
  driver::MmioRegisterSpace mmio_storage_, gtt_storage_;
  driver::IRegisterSpace* mmio_ = nullptr;
  uint64_t bar0_ = 0, bar2_ = 0;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false;
  bool dma_claimed_ = false;
  Optional<uint64_t> destination_;
  Optional<IntelIclMsi> msi_;
  bool line_attached_ = false;
  uint32_t line_ = 0;
  UniquePointer<IntelIclGt> gt_;
  UniquePointer<IntelIclDisplay> display_;
  Optional<intel_eu::IntelEuShaderBackend> shader_;
  UniquePointer<IntelIclGraphicsDevice> graphics_;   // (declared after the compiler it uses: destroyed before it)
};

// The EU ISA unit's description of the device's EUs (ExecutionUnitIsa.md: Gen11; Ice Lake, or Elkhart Lake for Elkhart and Jasper Lake;
// the stepping for its workarounds, Wa_1805992985 among them).
intel_eu::DeviceTraits eu_device_traits(const IclDevice& device);

// The status text of a start that failed at `step` of the GT.
const char* gt_failure_text(IclGtStep step);

void register_intel_icl(driver::DriverRegistry& registry);

}  // namespace hardware::intel_icl
