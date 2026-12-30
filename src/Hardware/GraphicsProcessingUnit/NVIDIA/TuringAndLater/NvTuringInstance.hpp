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
//   9. without GSP-RM (no firmware, or a boot that failed and left WPR2 clear) on a chip nouveau drives without it (1.4): the host of 7.2
//      (NvTuringHost: PMC, VRAM and VPR, FB, BAR2 and BAR1, the fault buffer, PFIFO, runlists, the FIFO interrupt), which offers kernel
//      copy channels. It is not started on the boot display (VGA class with I/O decoding left on by the firmware), whose console the
//      firmware still drives, nor when BAR2 cannot be mapped. A failed start is reported in the status and leaves the probe running.
//
//  10. with the host running, on a chip whose display the host drives (TU10x, TU11x, GA102 to GA107: section 12) and that is not fused
//      off (5.6): the VBIOS shadowed (VideoBios.md 6), its display tables opened (NvTuringDisplayBios), and the display of NvTuringDisplay
//      on the host's VRAM seen through BAR1 (the kernel's mapping of the aperture). A failure is reported in the status and leaves the
//      host and the probe running.
//  11. with GSP-RM running instead, on a chip with a display that is not fused off: the display through GSP-RM (NvTuringGspDisplay,
//      H3), started by NvTuringGsp on its host after the video engine (and stopped before it), on DisplayEvo's RM display.
//
// What the instance offers upward is the probe of DriverArchitecture.md 4.1 (identification and VRAM size), display() while the display
// of step 10 or step 11 runs, and, while GSP-RM runs with its NVDEC0 kernel channel, video_codec(): H.264 decoding on NVDEC
// (NvTuringVideoCodec, 13.3), and, while it runs, shader_backend(): the ShaderIsa unit's SM 7.x compiler for the chip's generation (TU10x SM 7.5 to
// GB20x SM 12.0). The 3D device is not brought up yet (status file item M3), so it offers no graphics_device(). The temperature belongs to GSP-RM (15) and is reported as unknown.
//
// suspend() takes the display down, waits for the host's kernel channels and stops the host (its channels do not survive), suspends GSP-RM (15.2) and lets go of the device (interrupts, message, decoding); resume() runs start() again, refusing a GPU
// that now identifies as another chip, and resumes GSP-RM (15.3) where it was suspended, or boots it cold when the resume fails. stop()
// unloads GSP-RM (15.1) and undoes everything start() did.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDisplayBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEngine.hpp"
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
  // NVDEC through GSP-RM: null until GSP-RM and its NVDEC0 channel run. The device stays for the instance's life (a decoder made from
  // it refuses work while the engine is down, and after a restart of the engine its session is broken).
  // The host-driven display (step 10): null when it is not running.
  IGraphicsProcessingUnit* display() override {
    if (!running_) return nullptr;
    if (display_ && display_->running()) return display_->display()->display();
    return gsp_display_ ? gsp_display_->display() : nullptr;
  }
  IVideoCodecDevice* video_codec() override { return running_ && codec_ && video_engine_->running() ? codec_.get() : nullptr; }
  // The chip's shader compiler (DriverArchitecture.md 4.4): null before start() or when the platform gave no allocator.
  gpu::IShaderBackend* shader_backend() override { return running_ && backend_.has_value() ? &backend_.value() : nullptr; }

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
  // The host without GSP-RM (step 9): null when it is not running.
  NvTuringHost* host() { return host_ && host_->running() ? host_.get() : nullptr; }
  // The display of step 10 (null when it does not run) and the VBIOS it was brought up from.
  NvTuringDisplay* host_display() { return display_ && display_->running() ? display_->display() : nullptr; }
  // The display through GSP-RM of step 11 (null when it does not run).
  NvTuringGspDisplay* gsp_display() { return gsp_display_ && gsp_display_->running() ? gsp_display_.get() : nullptr; }
  const NvTuringDisplayBios* display_bios() const { return display_bios_ ? display_bios_.get() : nullptr; }
  // For wait loops of later parts: the interrupt path's poll (walks the tree when no line is attached, runs the deferred work).
  void poll();

 private:
  [[nodiscard]] bool bring_up();
  [[nodiscard]] bool refuse(const char* text);
  [[nodiscard]] bool reset_and_wait();
  // Step 8. False only when the instance had to refuse (a reset that failed); a failed boot leaves the probe running.
  [[nodiscard]] bool start_gsp();
  // The video engine and its device (once; a failure leaves video_codec() null).
  void make_video();
  // Gives the GSP device and its memory back, after a function level reset when it was left Failed. True when it reset the function.
  bool reset_and_discard_gsp();
  void set_gsp_status(const char* reason);
  // Step 9.
  void start_host();
  void set_host_status(const char* step, const char* text);
  // Step 10.
  void start_display();
  void add_gsp_display_status();
  void add_display_status(const char* step, const char* text);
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
  Optional<nv_isa::NvIsaSm70Backend> backend_;   // made at the first start, for the chip identified then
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
  // The video engine and the device on it, made with the first GSP-RM start and kept for the instance's life (declared before gsp_,
  // which holds a pointer to the engine, so they are destroyed after it).
  UniquePointer<NvTuringGspVideoEngine> video_engine_;
  UniquePointer<NvTuringVideoCodec> codec_;
  // The display through GSP-RM, made with the first GSP-RM start on a chip with a display (declared before gsp_ for the same reason).
  UniquePointer<NvTuringGspDisplay> gsp_display_;
  UniquePointer<NvTuringGsp> gsp_;
  driver::MmioRegisterSpace bar2_storage_;
  // Destroyed only after bus mastering is put back off (tear_down): the GPU's flush register keeps pointing at the host's flush page.
  UniquePointer<NvTuringHost> host_;
  // Step 10: destroyed before the host goes (tear_down stops it first).
  NvTuringBar1Aperture bar1_aperture_;
  UniquePointer<NvTuringDisplayBios> display_bios_;
  UniquePointer<NvTuringHostDisplay> display_;
  bool running_ = false;
  char name_buffer_[48] = {};
  char status_buffer_[128] = {};
  char host_status_buffer_[192] = {};
  char display_status_buffer_[256] = {};
  const char* name_ = "NVIDIA Turing or later";
  const char* status_ = "not started";
};

}  // namespace hardware::nv_turing
