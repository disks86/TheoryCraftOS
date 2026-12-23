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

// The native display pipeline as the display device's backend (docs/Hardware/Broadcom/Vc4Display.md sections 7, 8, 12, 14, 15): the HVS, one CRTC per
// pixel valve and encoder it drives (HDMI ports and the BCM2835/BCM2711 VEC), the bind order of 7.1 with the firmware handover of section 8, a
// configuration applied as plane plans, FIFO assignment, output muxes, channel lists and the 12.4 enable order, the GEN4 load check and the BCM2711
// core clock of section 15, and the interrupts of section 14.
//
// Interrupts. Each pixel valve's line (vblank: flip completion and the first unmask of the underrun interrupt), the GEN4/GEN5 HVS line (underruns) and
// the BCM2711/BCM2712 `aon_intr` (HDMI hotplug) have a fast routine that takes no lock: it acknowledges its cause through write-one-to-clear registers
// (PV_INTSTAT, SCALER_DISPSTAT, CPU_CLEAR), folds what it saw into an atomic word and signals the deferred work, which does the rest under the backend's
// mutex. A line that could not be attached is polled: housekeeping() runs its routine. On the BCM2835 family the lines go through the BCM2835 interrupt
// controller, not a GIC, which the kernel's interrupt service does not deliver: everything there is polled.
//
// Not routed, because nothing above the unit can use them yet (status file, open gaps): the CEC inputs of `aon_intr` and the HDMI CEC parts, HDMI audio,
// the writeback engines and the `disp_intr` MOP/MOPLET inputs; the RetireRule::AtFlip list freeing needs no end-of-frame interrupt, so `disp_intr` is only
// quiesced. Their controllers stay masked.
//
// Lock order: the display device's mutex -> this backend's mutex. The deferred work takes only this backend's mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayL2Intc.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayVec.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::vc4_display {

// An interrupt line from the devicetree.
struct LineSetup {
  bool present = false;
  uint32_t number = 0;
  bool level = true;
  bool active_high = true;
};

// What the registration found and mapped.
// Without a hotplug interrupt (the BCM2835 family: the HDMI hotplug input has no controller this unit reads, 12.7), the connectors are looked at
// this often, as the DRM output poll does (drm_kms_helper_poll, every 10 s).
inline constexpr uint64_t kConnectorPollUs = 10'000'000;

struct NativeSetup {
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IInterruptLines* interrupts = nullptr;     // may be null: everything is polled
  driver::IResourceControl* resources = nullptr;     // may be null: then no output can be driven (HDMI and VEC switch clocks)
  const ChipInfo* chip = nullptr;                    // with the BCM2712 stepping already read
  DmaWindow dma{};                                   // what the HVS reaches (section 4); normally chip->dma
  VcMailbox* mailbox = nullptr;                      // may be null: no NOTIFY_DISPLAY_DONE, and the core clock maximum is unknown

  driver::IRegisterSpace* hvs = nullptr;
  const driver::PlatformDevice* hvs_device = nullptr;
  LineSetup hvs_line;

  struct PixelValveSetup {
    driver::IRegisterSpace* regs = nullptr;
    const PixelValveInfo* info = nullptr;
    LineSetup line;
  };
  PixelValveSetup pixel_valves[kMaxPixelValves];
  uint32_t pixel_valve_count = 0;

  struct HdmiSetup {
    uint8_t port = 0;
    driver::IRegisterSpace* blocks[reg::kHdmiBlockCount] = {};   // indexed by HdmiBlock
    const driver::PlatformDevice* device = nullptr;
    bool wifi_coexistence = false;
    II2cBus* ddc = nullptr;
    IHotplugLine* hotplug = nullptr;
  };
  HdmiSetup hdmi[2];
  uint32_t hdmi_count = 0;

  driver::IRegisterSpace* vec = nullptr;             // BCM2835 family and BCM2711 only
  const driver::PlatformDevice* vec_device = nullptr;

  driver::IRegisterSpace* aon_intr = nullptr;        // BCM2711, BCM2712
  LineSetup aon_line;
  driver::IRegisterSpace* disp_intr = nullptr;       // BCM2712
};

enum class NativeStatus : uint8_t {
  Ok,
  BadSetup,          // a required part is missing (allocator, time, chip, HVS window)
  OutOfMemory,
  HvsClock,          // an HVS clock answered an error
  HvsBringUp,        // Hvs::bring_up refused (hvs_status())
  BadIntc,           // an interrupt controller window is too small
  NoOutputs,         // no pixel valve with an encoder this backend can drive
  NoResources,       // outputs exist, but no IResourceControl to switch their clocks
};
const char* native_status_name(NativeStatus status);

class NativeOutputs final : public IOutputBackend {
 public:
  explicit NativeOutputs(const NativeSetup& setup) : setup_(setup) {}
  ~NativeOutputs() { stop(); }
  NativeOutputs(const NativeOutputs&) = delete;
  NativeOutputs& operator=(const NativeOutputs&) = delete;

  // Section 7.1 bind order: NOTIFY_DISPLAY_DONE and the core clock maximum, the HVS clocks and bring-up, the encoders, the CRTCs with the firmware
  // handover, the interrupt controllers, the deferred work and the lines. On failure everything done is undone and the reason kept.
  [[nodiscard]] NativeStatus start();
  void stop();
  bool started() const { return started_; }
  HvsStatus hvs_status() const { return hvs_status_; }
  driver::ResourceStatus clock_status() const { return clock_status_; }
  uint64_t firmware_max_core_hz() const { return firmware_max_core_hz_; }
  bool hvs_clock_assumed() const { return hvs_clock_assumed_; }   // the HVS clock is the firmware's (no resource control, or Unsupported)
  uint32_t handed_over() const { return handed_over_; }           // outputs the firmware left running and section 8 shut down
  uint32_t polled_lines() const { return polled_lines_; }
  uint32_t attached_lines() const { return attached_lines_; }
  bool threaded() const { return work_.threaded(); }

  // --- IOutputBackend
  const char* backend_name() const override { return "native"; }
  uint32_t output_count() const override { return output_count_; }
  ConnectorType output_type(uint32_t output) const override;
  const char* output_name(uint32_t output) const override;
  bool detect(uint32_t output) override;
  ConstByteView edid(uint32_t output) const override;
  ArrayView<const DisplayMode> fallback_modes(uint32_t output) const override;
  [[nodiscard]] bool check_mode(uint32_t output, DisplayMode& mode) const override;
  [[nodiscard]] Optional<uint64_t> scanout_address(uint64_t physical, uint64_t bytes) const override;
  [[nodiscard]] bool apply(ArrayView<const Scanout> scanouts) override;
  void disable_all() override;
  void housekeeping() override;
  bool take_hotplug() override { return __atomic_exchange_n(&hotplug_, false, __ATOMIC_ACQ_REL); }
  bool take_retrain() override { return __atomic_exchange_n(&retrain_, false, __ATOMIC_ACQ_REL); }
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  const char* last_error() const override { return error_.c_str(); }

  // Inspection (tests).
  Hvs* hvs() { return hvs_.get(); }
  ChannelLists* lists() { return lists_.get(); }
  HdmiEncoder* hdmi(uint32_t port) { return port < 2 ? hdmi_[port].get() : nullptr; }
  Optional<uint8_t> output_fifo(uint32_t output) const { return output < output_count_ ? outputs_[output].fifo : Optional<uint8_t>(); }
  uint64_t core_clock_required() const { return core_required_; }
  // Runs the fast routines and the deferred work in the caller (what an interrupt and the thread would do), for tests without lines.
  void poll_now() { housekeeping(); }

 private:
  struct Output {
    uint8_t pixel_valve = 0;
    ICrtcEncoder* encoder = nullptr;
    HdmiEncoder* hdmi = nullptr;
    Vec* vec = nullptr;
    ConnectorType type = ConnectorType::Unknown;
    FixedString<16> name;
    UniquePointer<Crtc> crtc;
    Optional<uint8_t> fifo;
    bool unmask_underrun = false;   // after the first vblank of a new enable (section 14)
  };
  // The context of one pixel valve's line.
  struct LineContext {
    NativeOutputs* self = nullptr;
    uint8_t pixel_valve = 0;
  };

  [[nodiscard]] NativeStatus bring_up();
  void tear_down();
  [[nodiscard]] driver::ResourceStatus hvs_clocks(bool on);
  void attach_lines();
  void detach_lines();
  void disable_locked();
  [[nodiscard]] bool check_locked(uint32_t output, DisplayMode& mode) const;
  [[nodiscard]] bool apply_locked(ArrayView<const Scanout> scanouts);
  void set_core_clock(uint64_t hertz);
  [[nodiscard]] bool refuse(const char* what, const char* why);
  void run_polled_routines();
  void unmask_hotplug();

  static bool on_pixel_valve(void* context);
  static bool on_hvs(void* context);
  static bool on_aon(void* context);
  static void on_work(void* context);
  void work();

  NativeSetup setup_;
  kernel::Mutex mutex_;
  UniquePointer<Hvs> hvs_;
  UniquePointer<ChannelLists> lists_;
  UniquePointer<PixelValve> pixel_valves_[kMaxPixelValves];
  LineContext line_contexts_[kMaxPixelValves];
  bool pv_attached_[kMaxPixelValves] = {};
  UniquePointer<HdmiRegs> hdmi_regs_[2];
  UniquePointer<HdmiEncoder> hdmi_[2];
  UniquePointer<Vec> vec_;
  UniquePointer<L2Intc> aon_;
  UniquePointer<L2Intc> disp_;
  Output outputs_[kMaxOutputs];
  uint32_t output_count_ = 0;
  driver::DeferredWork work_;
  bool hvs_attached_ = false, aon_attached_ = false;
  bool hvs_clocks_on_ = false, hvs_clock_assumed_ = false;
  bool started_ = false, suspended_ = false;
  HvsStatus hvs_status_ = HvsStatus::Ok;
  driver::ResourceStatus clock_status_ = driver::ResourceStatus::Ok;
  uint64_t firmware_max_core_hz_ = 0;
  uint64_t core_required_ = 0;
  uint32_t handed_over_ = 0;
  uint32_t polled_lines_ = 0, attached_lines_ = 0;
  // Written by the fast routines, taken by the deferred work.
  uint32_t vblank_pending_ = 0;   // bit n: pixel valve n
  uint32_t hvs_pending_ = 0;      // SCALER_DISPSTAT groups
  uint32_t aon_pending_ = 0;      // aon_intr inputs
  bool hotplug_ = false;
  uint64_t last_connector_poll_us_ = 0;   // (no hotplug interrupt: when housekeeping last asked for a detection)
  bool retrain_ = false;
  FixedString<96> error_;
};

}  // namespace hardware::vc4_display
