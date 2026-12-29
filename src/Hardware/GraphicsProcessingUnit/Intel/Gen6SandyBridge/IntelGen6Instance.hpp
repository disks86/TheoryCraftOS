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

// The driver instance of a Sandy Bridge graphics function (docs/Hardware/Intel/Gen6SandyBridge.md 7.1, 7.2 step 2, 9.6, 14, 15.6, 15.7;
// DriverArchitecture.md 3.14):
//
// start()   identifies the function from its configuration space (IDs, revision, class; section 1, at 00:02.0), switches memory decoding and
//           bus mastering on (INTx off: the unit uses MSI or polls), claims its DMA (3.10), sizes BAR 0 (4 MiB) and BAR 2 (the aperture,
//           never assumed), maps BAR 0's register half and its GTT half, reads the firmware's lit primary planes so that their GGTT
//           range and the swizzle setting are kept (7.2 step 2, 9.6: flicker-free hand-over), then brings the GT up (IntelGen6Gt: 7.1 to
//           7.4, 9, 14.3, 15.1 to 15.3), attaches one MSI vector when the platform has message lines (else the wait loops poll the
//           fast routine), starts the deferred work, the request tracker (golden context, kernel context: 10.5) and the heartbeat
//           thread of 15.6, the display (section 12, IntelGen6Display: DisplayLegacy's display device on the shared interrupt), the video
//           engine and its codec device, and last the 3D device (section 11: IntelGen6RenderEngine attached to the GT and the request
//           path, with its own render context; a new IntelGen6GraphicsDevice over it, initialized).
//           A display that cannot start (no PCH, no monitor) leaves the GT running without one: status() says so and display() is
//           null. Any other failure undoes what was done (the device is left as it was found) and names the step in status().
// stop()    the reverse: the 3D device is destroyed first (its buffers unbound while the GT runs), then the render and video engines
//           are detached (calls under way waited for), then the display, the request path and the GT.
// suspend() / resume()   15.7 through IntelGen6Requests (idle, kernel context, GT suspend; resume with the GT's 7.5 path).
// probe()   identification and the stolen-memory size (the GT has no temperature sensor of its own: -1).
//
// The CPU's maximum frequency for the ring table of 15.3 comes from CPUID (leaf 0x16 where the processor has it, else the frequency in
// the brand string, as Linux falls back to the TSC rate); set_cpu_frequency_source() replaces it (tests, a platform that knows better).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Display.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6I915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6RenderEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen6 {

// A primary plane the firmware left lit: its GGTT range (page aligned) and whether it is X-tiled.
struct FirmwareScanout {
  bool found = false;
  uint64_t ggtt = 0, bytes = 0;
  bool tiled = false;
};
// Reads the planes of pipes A and B (DSPCNTR bit 31 enable, bit 10 X tiling, DSPSTRIDE, DSPSURF, PIPESRC; DisplayLegacy's registers,
// the PCH-split pipes 0x1000 apart) through BAR 0. The first lit plane whose range fits the address space is returned.
FirmwareScanout firmware_scanout(driver::IRegisterSpace& registers, uint64_t address_space);

// What a CPU-frequency source returns: MHz, 0 when unknown.
using CpuFrequencySource = uint32_t (*)();
uint32_t cpuid_max_mhz();

class IntelGen6Instance final : public driver::IDriverInstance, private IIntelGen6Poll {
 public:
  static constexpr uint64_t kHeartbeatSliceUs = 10'000;

  explicit IntelGen6Instance(const driver::DriverBindContext& context);
  ~IntelGen6Instance() { stop(); }
  IntelGen6Instance(const IntelGen6Instance&) = delete;
  IntelGen6Instance& operator=(const IntelGen6Instance&) = delete;

  const char* name() const override { return identity_.name ? identity_.name : "Intel Sandy Bridge graphics"; }
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return running_ ? &probe_ : nullptr; }
  IGraphicsProcessingUnit* display() override;
  // The MFX video engine (IntelGen6VideoCodec.hpp): while running, null otherwise.
  IVideoCodecDevice* video_codec() override;
  // The 3D device (section 11, IntelGen6GraphicsDevice): while running, null otherwise, and null when the render engine could not be
  // attached or the device could not initialize (graphics_status() says why). A new device at every start(): objects of a device
  // handed out before stop() are gone with it. Each call points its present() at the display's scan-out buffer, the visible part of
  // the current mode (when the display runs and has a buffer; otherwise present() refuses).
  graphics::IGraphicsDevice* graphics_device() override;

  // For the layers on top (the i915 interface, the display) and for tests; null before start() and after stop().
  IntelGen6Gt* gt() { return gt_.get(); }
  IntelGen6Requests* requests() { return requests_.get(); }
  IntelGen6VideoEngine* video_engine() { return video_engine_.get(); }
  // The render and blitter path of the 3D device (lives as long as the instance; attached while running).
  IntelGen6RenderEngine* render_engine() { return render_engine_.get(); }
  // The 3D device itself (null as graphics_device()), without touching the present surface.
  IntelGen6GraphicsDevice* graphics_part() { return running_ && graphics_ ? graphics_.get() : nullptr; }
  // Why there is no 3D device: Ok when it runs, else the attach or initialize status of the last start().
  intel_mem::MemStatus graphics_status() const { return graphics_status_; }
  const Identity& identity() const { return identity_; }
  bool interrupt_attached() const { return line_attached_; }
  bool heartbeat_running() const { return heartbeat_ != nullptr; }
  const FirmwareScanout& firmware_framebuffer() const { return scanout_; }
  // The display part (null before start(), after stop(), and when the display did not start).
  IntelGen6Display* display_part() { return display_ && display_->running() ? display_.get() : nullptr; }
  // Why the display did not start (None when it runs or was not wanted).
  Gen6DisplayError display_error() const { return display_error_; }
  // Whether the next start() brings the display up (default true; tests of the GT alone switch it off).
  void set_display_wanted(bool wanted) { display_wanted_ = wanted; }
  uint64_t aperture_bytes() const { return aperture_bytes_; }
  // Section 17: the GETPARAM facts of this GT as it runs (BadArgument / NotReady from i915_facts).
  [[nodiscard]] intel_mem::MemStatus i915(intel_mem::I915DeviceFacts* out, uint64_t system_memory_bytes = 0, uint64_t system_memory_free = 0);

  // The APIC ID MSI messages go to (default: core 0's).
  void set_message_destination(uint64_t apic_id) { destination_ = Optional<uint64_t>(apic_id); }
  static void set_cpu_frequency_source(CpuFrequencySource source);
  // Options for the next start() (tests: a smaller ring, no reset).
  GtOptions& gt_options() { return options_; }
  RequestsConfig& requests_config() { return requests_config_; }
  GdLimits& graphics_limits() { return graphics_limits_; }
  // The render engine's batch timeout for the next start() (the engine is made at the first start; tests: shorter).
  void set_render_timeout_us(uint64_t timeout_us) { render_timeout_us_ = timeout_us; }

 private:
  class Probe final : public IGpuProbe {
   public:
    explicit Probe(IntelGen6Instance& owner) : owner_(owner) {}
    const char* name() const override { return owner_.name(); }
    const char* status() const override { return owner_.running_ ? "identified" : "not running"; }
    [[nodiscard]] bool start() override { return owner_.running_; }
    [[nodiscard]] bool resume() override { return owner_.running_; }
    uint64_t vram_bytes() const override;
    int32_t temperature_millicelsius() override { return -1; }

   private:
    IntelGen6Instance& owner_;
  };

  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool map_bars();
  [[nodiscard]] bool attach_interrupt();
  void start_display();
  void start_video();
  void start_graphics();
  void stop_graphics();
  void update_present_surface();
  void detach_interrupt();
  void stop_heartbeat();
  void poll() override;
  static bool on_interrupt(void* context);
  static void on_work(void* context);
  static void heartbeat_main(void* context);

  driver::DriverBindContext context_;
  Identity identity_;
  const char* status_ = "not started";
  IntelGen6PciConfig config_;
  driver::MmioRegisterSpace registers_storage_, gtt_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* gtt_ = nullptr;
  uint64_t aperture_bytes_ = 0;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false, dma_claimed_ = false, running_ = false;
  FirmwareScanout scanout_;
  GtOptions options_;
  RequestsConfig requests_config_;
  UniquePointer<IntelGen6Gt> gt_;
  UniquePointer<IntelGen6Requests> requests_;
  UniquePointer<IntelGen6DisplayGtLink> display_link_;
  UniquePointer<IntelGen6Display> display_;
  // The video engine and its codec device live as long as the instance (sessions hold references to them); the engine is attached
  // to each GT the instance starts and detached before that GT goes.
  UniquePointer<IntelGen6VideoEngine> video_engine_;
  UniquePointer<IntelGen6VideoCodec> video_codec_;
  bool video_ready_ = false;
  // The render engine lives as long as the instance (like the video engine); the 3D device is made at every start and destroyed at
  // stop, before the engine is detached.
  UniquePointer<IntelGen6RenderEngine> render_engine_;
  UniquePointer<IntelGen6GraphicsDevice> graphics_;
  GdLimits graphics_limits_;
  uint64_t render_timeout_us_ = IntelGen6RenderEngine::kDefaultTimeoutUs;
  intel_mem::MemStatus graphics_status_ = intel_mem::MemStatus::NotReady;
  bool render_attached_ = false;
  uint32_t display_max_width_ = 0, display_max_height_ = 0;   // the scan-out buffer's size (Gen6DisplayConfig)
  GdPresentSurface present_;                                  // what the device was last pointed at
  IntelGen6Display* live_display_ = nullptr;   // what the deferred work reads (atomic)
  bool display_wanted_ = true;
  Gen6DisplayError display_error_ = Gen6DisplayError::None;
  IntelGen6Gt* live_gt_ = nullptr;             // what the fast routine reads (atomic)
  IntelGen6Requests* live_requests_ = nullptr; // what the deferred work reads (atomic)
  Optional<PciMsi> msi_;
  Optional<uint64_t> destination_;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  driver::DeferredWork work_;
  uint32_t pending_gt_ = 0, pending_pm_ = 0;   // atomics: what the fast routine acknowledged
  kernel::Thread* heartbeat_ = nullptr;
  bool heartbeat_stop_ = false;                // atomic
  Probe probe_{*this};
};

// The PCI matches of section 1 (seven device IDs, class 0x03), for the registration and its tests.
ArrayView<const driver::PciMatch> intel_gen6_pci_matches();

void register_intel_gen6(driver::DriverRegistry& registry);

}  // namespace hardware::intel_gen6
