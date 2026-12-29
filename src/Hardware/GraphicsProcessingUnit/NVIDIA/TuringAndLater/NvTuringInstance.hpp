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

// The driver instance of one Turing-or-later GPU (docs/Hardware/Nvidia/TuringAndLater.md checklist steps 1 to 3 and 5, sections 1.2, 4.1,
// 4.4, 5.5, 5.6, 7.1, 14.1 and 15; DriverArchitecture.md 3.14 and 4.1). start() does, in order:
//
//   1. the BAR walk of 4.1 with sizes and the Resizable BAR entries (NvTuringPci), memory decoding and bus mastering;
//   2. BAR0 (16 MiB) through driver_register_space();
//   3. identification by BOOT_0 / BOOT_1 / BOOT_42 (1.2): a chip older than Turing, after GB20x or not in the table is refused, with the
//      device left as it was, so the host offers it to the next unit;
//   4. the wait for the GPU's own boot (7.1: GFW on Turing to Ada, the FSP on Hopper and Blackwell);
//   5. on the booter chips (Turing to Ada), WPR2 left set by a previous driver (GspRm.md 7.2 step 1): the whole-GPU reset of 15 (a PCI
//      Express function level reset), the GFW wait again, and a refusal if WPR2 is still set;
//   6. VRAM size (5.5), the display fuse (5.6), the engines of the device information table (4.4);
//   7. the interrupt path (NvTuringIrq): the message line with MSI where the platform has one, polling otherwise, the tree armed;
//   8. 7.4: GSP-RM through NvTuringGsp when the services carry a firmware source (the FWSEC inputs from the VBIOS on booter chips, the
//      boot, the GSP vector on the interrupt path). Without a firmware source, or when the boot fails, the instance stays a probe and its
//      status says why ("identified", "identified; GSP-RM: no firmware: ..."). A boot that left the GPU in a state it could not be
//      brought down from is followed by a function level reset before the device's memory is given back (GspRm R3).
//
// What the instance offers upward is the probe of DriverArchitecture.md 4.1 (identification and VRAM size): channels, display, the 3D
// device and video are not brought up by this instance yet (status file items E, H2, I, M3), so it offers no display(), graphics_device()
// or video_codec(). The temperature belongs to GSP-RM (15) and is reported as unknown.
//
// suspend() suspends GSP-RM (15.2) and lets go of the device (interrupts, message, decoding); resume() runs start() again, refusing a GPU
// that now identifies as another chip, and resumes GSP-RM (15.3) where it was suspended, or boots it cold when the resume fails. stop()
// unloads GSP-RM (15.1) and undoes everything start() did.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPci.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

class NvTuringInstance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit NvTuringInstance(const driver::DriverBindContext& context) : context_(context) {}
  ~NvTuringInstance() { tear_down(); }
  NvTuringInstance(const NvTuringInstance&) = delete;
  NvTuringInstance& operator=(const NvTuringInstance&) = delete;

  // IDriverInstance and IGpuProbe share name(), status(), start() and resume().
  const char* name() const override { return name_; }
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return running_ ? this : nullptr; }

  uint64_t vram_bytes() const override { return running_ ? vram_bytes_ : 0; }
  // 15: thermal control and its sensors are GSP-RM's (and the PMU firmware's without GSP); the host has no sensor of its own to read.
  int32_t temperature_millicelsius() override { return -1; }

  // What start() found, for the boot log and the tests.
  bool running() const { return running_; }
  const NvTuringIdentity& identity() const { return identity_; }
  const NvTuringPciBars& bars() const { return bars_; }
  const NvTuringEngines& engines() const { return engines_; }
  bool engines_listed() const { return engines_listed_; }   // false: the chip's engines come from GSP-RM (not read here)
  bool display_fused_off() const { return display_fused_off_; }
  uint8_t dma_bits() const { return dma_bits_; }
  uint32_t function_resets() const { return function_resets_; }
  NvTuringIrq* interrupts() { return irq_.has_value() ? &irq_.value() : nullptr; }
  // GSP-RM (7.4): null when it was not booted (no firmware source) or the boot failed and left nothing to keep.
  NvTuringGsp* gsp() { return gsp_ ? gsp_.get() : nullptr; }
  bool gsp_running() const { return gsp_ && gsp_->running(); }
  // For wait loops of later parts: the interrupt path's poll (walks the tree when no line is attached, runs the deferred work).
  void poll();

 private:
  [[nodiscard]] bool bring_up();
  [[nodiscard]] bool refuse(const char* text);
  [[nodiscard]] bool reset_and_wait();
  // Step 8. False only when the instance had to refuse (a reset that failed); a failed boot leaves the probe running.
  [[nodiscard]] bool start_gsp();
  // Gives the GSP device and its memory back, after a function level reset when it was left Failed. True when it reset the function.
  bool reset_and_discard_gsp();
  void set_gsp_status(const char* reason);
  // `keep_suspended_gsp`: suspend() keeps a suspended GSP-RM for resume(); every other caller unloads or discards it.
  void tear_down(bool keep_suspended_gsp = false);
  void compose_name();

  driver::DriverBindContext context_;
  NvTuringPciConfig config_;
  NvTuringPciBars bars_;
  uint16_t command_ = 0;
  bool command_saved_ = false;
  driver::MmioRegisterSpace bar0_storage_;
  driver::IRegisterSpace* bar0_ = nullptr;
  NvTuringIdentity identity_;
  NvTuringEngines engines_;
  bool engines_listed_ = false;
  uint64_t vram_bytes_ = 0;
  bool display_fused_off_ = false;
  uint8_t dma_bits_ = 0;
  uint32_t function_resets_ = 0;
  uint16_t suspended_chipset_ = 0;   // the chip of the last start, checked on resume
  Optional<NvTuringPciMsi> msi_;
  Optional<NvTuringIrq> irq_;
  // The message line of the first start, kept across stop/suspend and the next start: the platform cannot take a line back, so a
  // new one per resume would use up the vectors.
  Optional<driver::IInterruptLines::MessageLine> message_line_;
  UniquePointer<NvTuringGsp> gsp_;
  bool running_ = false;
  char name_buffer_[48] = {};
  char status_buffer_[128] = {};
  const char* name_ = "NVIDIA Turing or later";
  const char* status_ = "not started";
};

}  // namespace hardware::nv_turing
