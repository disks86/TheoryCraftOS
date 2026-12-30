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

// The driver instance of the Gen8 unit (docs/Hardware/Intel/Gen8Broadwell.md 4, 7, 14, 15.3; DriverArchitecture.md 3): the PCI function
// at 00:02.0 enabled (memory decoding, bus mastering, INTx off), BAR 0's register half and GGTT half mapped, BAR 2's length as the
// aperture, the device's DMA claimed before it gets its first address, the GT brought up (IntelGen8Gt), MSI with a fallback to polling,
// the deferred work and a heartbeat thread for hang detection (15.4). An IGpuProbe reports what the probe layer asks for.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8DisplayPart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GraphicsPart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8VideoPart.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace kernel {
class Thread;
}

namespace hardware::intel_gen8 {

class IntelGen8Instance final : public driver::IDriverInstance {
 public:
  static constexpr uint64_t kHeartbeatSliceUs = 10'000;
  static constexpr uint64_t kHeartbeatPeriodUs = 500'000;   // a look at every engine's progress (15.4 detects at kHangTimeoutUs)
  static constexpr uint32_t kPciRevisionClass = 0x08;
  static constexpr uint8_t kDisplayClass = 0x03;

  explicit IntelGen8Instance(const driver::DriverBindContext& context);
  ~IntelGen8Instance() { stop(); }
  IntelGen8Instance(const IntelGen8Instance&) = delete;
  IntelGen8Instance& operator=(const IntelGen8Instance&) = delete;

  const char* name() const override;
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return running() ? &probe_ : nullptr; }
  // The display (section 12, through the display factory): null without one, before start(), after stop(), and when it did not start.
  IGraphicsProcessingUnit* display() override;
  // The video engines (section 13, through the video factory): made after the GT, shut down before it; null without a factory, when
  // not running, or when the GT has no video engine.
  IVideoCodecDevice* video_codec() override { return running() && video_ && video_->open() ? video_.get() : nullptr; }
  IIntelGen8VideoPart* video_part() { return video_.get(); }
  // The video part made at the next start() (the registration passes gen8_make_video; null: no video).
  void set_video_factory(Gen8VideoFactory factory) { video_factory_ = factory; }
  // The 3D device (section 11, through the graphics factory): made after the GT, shut down before it, suspended before the GT and
  // resumed after it; it presents through the display part. Null without a factory, when not running, or when it did not initialize.
  graphics::IGraphicsDevice* graphics_device() override { return running() && graphics_ && graphics_->ready() ? graphics_.get() : nullptr; }
  IIntelGen8GraphicsPart* graphics_part() { return graphics_.get(); }
  void set_graphics_factory(Gen8GraphicsFactory factory) { graphics_factory_ = factory; }

  // For the layers on top and for tests; null before start() and after stop().
  IntelGen8Gt* gt() { return gt_.get(); }
  const Gen8DeviceInfo* device() const { return device_; }
  uint8_t revision() const { return revision_; }
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool interrupt_attached() const { return line_attached_; }
  bool heartbeat_running() const { return heartbeat_ != nullptr; }
  bool vga_decoding() const { return vga_decoding_; }       // GMCH control bit 1 clear: the legacy VGA ranges still decode (4.1)
  uint64_t aperture_bytes() const { return aperture_bytes_; }
  uint64_t heartbeats() const { return __atomic_load_n(&heartbeats_, __ATOMIC_ACQUIRE); }

  // The APIC ID MSI messages go to (default: core 0's).
  void set_message_destination(uint64_t apic_id) { destination_ = Optional<uint64_t>(apic_id); }
  // Options for the next start() (tests: a shorter default-context timeout; the firmware framebuffer's GGTT range from the display).
  Gen8GtOptions& gt_options() { return options_; }
  // The display part made at the next start() (the registration passes gen8_make_display; null: no display, the GT runs its interrupts
  // standalone). With a display: the firmware's scan-out range is read before the GT's step 3 and kept (unless gt_options() names one),
  // the GT comes up with the display owning the master register, and the display starts after the GT and the interrupt line; a display
  // that does not start leaves the GT running standalone ("running (no display)"). Suspend takes the display down before the GT, resume
  // brings it back after; a display that fails either is stopped and the GT keeps running without it.
  void set_display_factory(Gen8DisplayFactory factory) { display_factory_ = factory; }
  IIntelGen8DisplayPart* display_part() { return display_ && display_->running() ? display_.get() : nullptr; }
  // Why the last display start failed (empty: it runs, or there is none).
  const char* display_error() const { return display_error_; }
  // The firmware framebuffer range found at the last start().
  const Gen8FirmwareScanout& firmware_scanout() const { return firmware_scanout_; }
  // 0: no heartbeat thread (the owner calls gt()->heartbeat()).
  void set_heartbeat_period(uint64_t us) { heartbeat_period_us_ = us; }

 private:
  class Probe final : public IGpuProbe {
   public:
    explicit Probe(IntelGen8Instance& owner) : owner_(owner) {}
    const char* name() const override { return owner_.name(); }
    const char* status() const override { return owner_.running() ? "identified" : "not running"; }
    [[nodiscard]] bool start() override { return owner_.running(); }
    [[nodiscard]] bool resume() override { return owner_.running(); }
    // Gen8 has no memory of its own: the stolen range is what the GPU has to itself (4.1).
    uint64_t vram_bytes() const override;
    // Section 15 gives the GT no temperature sensor the driver reads (the package sensor belongs to the CPU's thermal driver).
    int32_t temperature_millicelsius() override { return -1; }

   private:
    IntelGen8Instance& owner_;
  };

  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool map_bars();
  [[nodiscard]] bool attach_interrupt();
  void detach_interrupt();
  void stop_heartbeat();
  void start_display();
  void drop_display(const char* why);
  static bool on_interrupt(void* context);
  static IGraphicsProcessingUnit* present_target(void* context);
  static void on_work(void* context);
  static void heartbeat_main(void* context);

  driver::DriverBindContext context_;
  const Gen8DeviceInfo* device_ = nullptr;
  uint8_t revision_ = 0;
  const char* status_ = "not started";
  IntelGen8PciConfig config_;
  driver::MmioRegisterSpace registers_storage_, gtt_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* gtt_ = nullptr;
  uint64_t aperture_bytes_ = 0;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false, dma_claimed_ = false, vga_decoding_ = false;
  bool running_ = false;   // atomic
  Gen8GtOptions options_;
  uint64_t heartbeat_period_us_ = kHeartbeatPeriodUs;
  UniquePointer<IntelGen8Gt> gt_;
  UniquePointer<IIntelGen8VideoPart> video_;
  Gen8VideoFactory video_factory_ = nullptr;
  UniquePointer<IIntelGen8GraphicsPart> graphics_;
  Gen8GraphicsFactory graphics_factory_ = nullptr;
  IntelGen8Gt* live_gt_ = nullptr;   // what the fast routine and the threads read (atomic)
  Optional<IntelGen8Msi> msi_;
  Optional<uint64_t> destination_;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  Gen8DisplayFactory display_factory_ = nullptr;
  UniquePointer<IIntelGen8DisplayPart> display_;
  IIntelGen8DisplayPart* live_display_ = nullptr;   // what the fast routine and the deferred work read (atomic)
  const char* display_error_ = "";
  Gen8FirmwareScanout firmware_scanout_;
  driver::DeferredWork work_;
  kernel::Thread* heartbeat_ = nullptr;
  bool heartbeat_stop_ = false;   // atomic
  uint64_t heartbeats_ = 0;       // atomic
  Probe probe_{*this};
};

ArrayView<const driver::PciMatch> intel_gen8_pci_matches();

void register_intel_gen8(driver::DriverRegistry& registry);

}  // namespace hardware::intel_gen8
