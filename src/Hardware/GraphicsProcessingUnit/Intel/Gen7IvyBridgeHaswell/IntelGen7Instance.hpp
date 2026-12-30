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

// The driver instance of a Gen7 graphics function (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 1, 4, 7, 14, 15, 18 item 20;
// DriverArchitecture.md 3.10, 3.11, 3.14):
//
// start()   identifies the function from its configuration space (vendor, device, subsystem for the Quanta board, revision, class;
//           at 00:02.0), sizes BAR 0 (4 MiB) and BAR 2 (the aperture) with decoding off, maps BAR 0's register half and its GGTT half,
//           switches memory decoding and bus mastering on (INTx off: MSI or polling), claims the function's DMA, then brings the GT up
//           (IntelGen7Device: section 7), attaches one MSI vector when the platform has message lines (else the periodic thread polls
//           the interrupt registers), starts the deferred work and the periodic thread (every 5 ms: the counters, heartbeats and hang
//           recovery, parking). Any failure undoes what was done (the function is left as it was found) and names the step in status().
// stop()    the reverse.
// suspend() / resume()   section 18 item 20 through IntelGen7Device (the MSI capability is set up again on resume).
// probe()   identification and the stolen memory the GPU has to itself (no temperature sensor of its own: -1).
// display() the display engine through DisplayLegacy (IntelGen7Display, section 12), started after the GT and its interrupt line when
//           wanted (set_display()); null when it did not start (display_error(): the Quanta board, no PCH, Bay Trail's unshared
//           sideband, no monitor, ...). The GT runs without it. Stopped and suspended before the GT, resumed after it; told after a
//           full GT reset (the periodic thread sees the hang tracker's full-reset count change).
// graphics_device()   the 3D device (IntelGen7GraphicsDevice, G13), made after the GT and the display when wanted (set_graphics(), default
//           on); null when it could not be made (graphics_error()). Suspended before the GT and the display, resumed after them,
//           destroyed before the GT stops. Its present() shows images on display().
// video_codec()   the video engine's decode sessions (IntelGen7VideoDevice, I2), made after the 3D device when wanted (set_video(), default
//           on); null when it could not be made (video_error()). Suspended and resumed with the 3D device, destroyed before the GT stops
//           (a session still open is refused every picture from then on).
//
// The CPU's maximum frequency for the ring/IA table of section 15 comes from CPUID (leaf 0x16, else the brand string's frequency);
// set_cpu_frequency_source() replaces it (tests, a platform that knows better). A hypervisor (CPUID leaf 1 ECX bit 31) marks the
// function as virtualized: stolen memory is then not used (section 4).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Display.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Resources.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace kernel {
class Thread;
}

namespace hardware::intel_gen7 {

// What a CPU-frequency source returns: MHz, 0 when unknown.
using CpuFrequencySource = uint32_t (*)();
uint32_t cpuid_max_mhz();
// The frequency in a CPUID brand string ("... @ 3.40GHz", "... 2400MHz"): MHz, 0 when there is none.
uint32_t brand_string_mhz(ArrayView<const char> brand);
bool cpuid_hypervisor();

class IntelGen7Instance final : public driver::IDriverInstance {
 public:
  static constexpr uint64_t kTickUs = IntelGen7Pmu::kPeriodNs / 1000;   // 5 ms
  static constexpr uint64_t kSliceUs = 1'000;
  static constexpr uint16_t kCommandIntxDisable = 1u << 10;

  explicit IntelGen7Instance(const driver::DriverBindContext& context);
  ~IntelGen7Instance() { stop(); }
  IntelGen7Instance(const IntelGen7Instance&) = delete;
  IntelGen7Instance& operator=(const IntelGen7Instance&) = delete;

  const char* name() const override;
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return running() ? &probe_ : nullptr; }
  IGraphicsProcessingUnit* display() override;
  graphics::IGraphicsDevice* graphics_device() override;
  IVideoCodecDevice* video_codec() override;

  // For the layers on top and for tests; null before start() and after stop().
  IntelGen7Device* device() { return device_.get(); }
  const Gen7Variant& variant() const { return variant_; }
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool interrupt_attached() const { return line_attached_; }
  bool ticking() const { return ticker_ != nullptr; }
  uint64_t ticks() const { return __atomic_load_n(&ticks_, __ATOMIC_ACQUIRE); }
  uint64_t aperture_bytes() const { return aperture_bytes_; }

  // The APIC ID MSI messages go to (default: core 0's).
  void set_message_destination(uint64_t apic_id) { destination_ = Optional<uint64_t>(apic_id); }
  static void set_cpu_frequency_source(CpuFrequencySource source);
  // Options for the next start(): the bit-6 swizzle of section 7 step 7; whether the periodic thread runs (tests drive tick()).
  GtSetupOptions& gt_options() { return gt_options_; }
  void set_ticker(bool on) { ticker_wanted_ = on; }
  // Whether the next start() brings the display up (default on), and the display's options (size, VBT, the Bay Trail sideband).
  void set_display(bool on) { display_wanted_ = on; }
  Gen7DisplayConfig& display_options() { return display_options_; }
  Gen7DisplayError display_error() const { return display_error_; }
  // Whether the next start() makes the 3D device (default on); why it was not made (None when it was or was not wanted).
  void set_graphics(bool on) { graphics_wanted_ = on; }
  Gen7GdFailure graphics_error() const { return graphics_error_; }
  IntelGen7GraphicsDevice* graphics_part() { return running() ? graphics_.get() : nullptr; }
  // Whether the next start() makes the video device (default on); why it was not made.
  void set_video(bool on) { video_wanted_ = on; }
  Gen7VideoFailure video_error() const { return video_error_; }
  IntelGen7VideoDevice* video_part() { return running() ? video_.get() : nullptr; }
  IntelGen7Display* display_part() { return running() && display_ && display_->running() ? display_.get() : nullptr; }
  // What the periodic thread does once (for tests without the thread): poll the interrupt registers when no line is attached, then
  // IntelGen7Device::tick().
  void tick_once();

 private:
  class Probe final : public IGpuProbe {
   public:
    explicit Probe(IntelGen7Instance& owner) : owner_(owner) {}
    const char* name() const override { return owner_.name(); }
    const char* status() const override { return owner_.running() ? "identified" : "not running"; }
    [[nodiscard]] bool start() override { return owner_.running(); }
    [[nodiscard]] bool resume() override { return owner_.running(); }
    uint64_t vram_bytes() const override;
    int32_t temperature_millicelsius() override { return -1; }

   private:
    IntelGen7Instance& owner_;
  };

  [[nodiscard]] bool fail(const char* status);
  void fail_device(const char* prefix);
  [[nodiscard]] bool map_bars();
  [[nodiscard]] bool enable_function();
  [[nodiscard]] bool attach_interrupt();
  void detach_interrupt();
  void stop_ticker();
  void start_display();
  void stop_display();
  void service_display();
  void start_graphics();
  void stop_graphics();
  void start_video();
  void stop_video();
  static IGraphicsProcessingUnit* display_of(void* context);
  static bool on_interrupt(void* context);
  static void on_work(void* context);
  static void ticker_main(void* context);

  driver::DriverBindContext context_;
  Gen7Variant variant_;
  const char* status_ = "not started";
  char status_text_[96] = {};
  Optional<IntelGen7PciConfig> config_;
  driver::MmioRegisterSpace registers_storage_, gtt_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* gtt_ = nullptr;
  uint64_t aperture_bytes_ = 0;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false, dma_claimed_ = false;
  bool running_ = false;   // atomic
  GtSetupOptions gt_options_;
  bool ticker_wanted_ = true;
  UniquePointer<IntelGen7Device> device_;
  bool display_wanted_ = true;
  Gen7DisplayConfig display_options_;
  Gen7DisplayError display_error_ = Gen7DisplayError::None;
  UniquePointer<IntelGen7DisplayGtLink> display_link_;
  UniquePointer<IntelGen7Display> display_;
  bool graphics_wanted_ = true;
  Gen7GdFailure graphics_error_ = Gen7GdFailure::None;
  UniquePointer<IntelGen7GraphicsDevice> graphics_;
  bool video_wanted_ = true;
  Gen7VideoFailure video_error_ = Gen7VideoFailure::None;
  UniquePointer<IntelGen7VideoDevice> video_;
  IntelGen7Display* live_display_ = nullptr;   // what the deferred work reads (atomic)
  uint32_t seen_full_resets_ = 0;              // the periodic thread's copy of the hang tracker's count
  IntelGen7Device* live_ = nullptr;   // what the interrupt routine and the threads read (atomic)
  Optional<PciMsi> msi_;
  Optional<uint64_t> destination_;
  Optional<driver::IInterruptLines::MessageLine> message_;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  driver::DeferredWork work_;
  kernel::Thread* ticker_ = nullptr;
  bool ticker_stop_ = false;   // atomic
  uint64_t ticks_ = 0;         // atomic
  Probe probe_{*this};
};

// The PCI matches of section 1 (the generated ID table, class 0x03), for the registration and its tests.
ArrayView<const driver::PciMatch> intel_gen7_pci_matches();

void register_intel_gen7(driver::DriverRegistry& registry);

}  // namespace hardware::intel_gen7
