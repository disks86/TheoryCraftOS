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

// One HDMI controller as a CRTC encoder (docs/Hardware/Broadcom/Vc4Display.md sections 12.7 to 12.8, 8 steps 3 to 5, 15 "Runtime power (HDMI)"):
// reset, runtime resume and suspend, the clocks of a mode, the PHY, the timings, the CSC, video on and off, the infoframes in the packet RAM, scrambling
// through SCDC, hotplug detection with the EDID over DDC.
//
// Clocks and the reset line go through IResourceControl by their device tree names: `hdmi` (the HSM), `pixel` (BCM2835 only), `bvb`, `audio` and `cec`
// (BCM2711/2712), and the controller's only reset (empty name). The DDC bus (an I2C controller of its own, outside this document) and the `hpd-gpios`
// line are lent as interfaces; either may be missing.
//
// Not synchronized: the display device serializes calls (the shared `hd` block holds both BCM2711/2712 controllers' VID_CTL and MAI registers). The
// sequences sleep (1 us .. 1000 ms waits through ITimeSource), so they run in a thread, never in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiMode.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiRegs.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::vc4_display {

// The `hpd-gpios` line of the device tree (a GPIO this unit does not drive): active means connected.
class IHotplugLine {
 public:
  virtual bool connected() = 0;

 protected:
  IHotplugLine() = default;
  ~IHotplugLine() = default;
};

// Waits of 12.7 and section 6.
inline constexpr uint64_t kHdmiResetPulseUs = 1;
inline constexpr uint64_t kHdmiActivePollUs = 1'000'000;
inline constexpr uint64_t kHdmiPacketPollUs = 100'000;
inline constexpr uint64_t kHdmiRecenterWaitUs = 1'000;
inline constexpr uint64_t kHdmiRecenterPollUs = 1'000;
inline constexpr uint64_t kHdmiPostDisableWaitUs = 1'000;
inline constexpr uint64_t kScramblingCheckUs = 1'000'000;
inline constexpr uint32_t kCecTickHz = 40'000;

// SCDC (I2C address 0x54): TMDS_Config and Scrambler_Status.
inline constexpr uint8_t kScdcAddress = 0x54;
inline constexpr uint8_t kScdcTmdsConfig = 0x20, kScdcScramblerStatus = 0x21;
inline constexpr uint8_t kScdcScramblingEnable = 1u << 0, kScdcHighTmdsRatio = 1u << 1, kScdcScramblingStatus = 1u << 0;

enum class HdmiStatus : uint8_t {
  Ok,
  NoResources,      // no IResourceControl: the clocks cannot be switched
  ClockFailed,      // a clock or the reset line answered an error
  HsmStopped,       // the HSM clock rate reads 0 (BCM2835 registers would stall the CPU)
  BadMode,          // hdmi_check_mode or the timing fields refused the mode
  PhyRefused,       // no VCO divider for the TMDS rate
  NotActive,        // HDMI_ACTIVE did not follow MODE_HDMI within 1000 ms
  PacketTimeout,    // a packet RAM slot did not report its new state within 100 ms
  RecenterTimeout,  // RECENTER_DONE did not come within 1 ms
};
const char* hdmi_status_name(HdmiStatus status);

enum class HdmiConnection : uint8_t { Disconnected, Connected, Unknown };

struct HdmiConfig {
  uint8_t port = 0;
  uint64_t max_tmds_hz = 0;
  uint64_t firmware_max_core_hz = 0;
  bool wifi_coexistence = false;
  const char* spd_vendor = "Broadcom";
  const char* spd_product = "VideoCore";
};

class HdmiEncoder final : public ICrtcEncoder {
 public:
  HdmiEncoder(allocators::IAllocator& allocator, HdmiRegs& regs, driver::IResourceControl* resources, const driver::PlatformDevice& device,
              driver::ITimeSource& time, const HdmiConfig& config, II2cBus* ddc = nullptr, IHotplugLine* hotplug = nullptr);

  HdmiVariant variant() const { return regs_.variant(); }
  // What the next enable sends, and the HDR metadata (none: no DRM infoframe).
  void set_output(const HdmiOutput& output) { output_ = output; }
  const HdmiOutput& output() const { return output_; }
  void set_hdr(const HdrMetadata* metadata);
  // The mode filter / atomic check with this port's limits and the sink's capabilities (adjusts the mode as hdmi_check_mode does).
  [[nodiscard]] HdmiModeStatus check(DisplayMode& mode) const;
  HdmiLimits limits() const;

  // --- ICrtcEncoder (12.4, 12.6, section 8)
  Encoder kind() const override { return config_.port == 0 ? Encoder::Hdmi0 : Encoder::Hdmi1; }
  [[nodiscard]] bool pre_configure(const DisplayMode& mode) override;
  [[nodiscard]] bool pre_enable(const DisplayMode& mode) override;
  [[nodiscard]] bool post_enable(const DisplayMode& mode) override;
  void post_disable() override;
  void power_down() override;
  [[nodiscard]] bool take_over() override;
  HdmiStatus last_status() const { return status_; }
  bool running() const { return running_; }

  // --- Runtime power (15): references; the first resumes, the last suspends.
  [[nodiscard]] HdmiStatus runtime_get();
  void runtime_put();
  uint32_t runtime_references() const { return references_; }
  // System suspend leaves no reference; resume needs none of its own (the next use resumes).

  // --- Hotplug and EDID (12.7 Hotplug). Powers the controller around the detection.
  HdmiConnection detect();
  ConstByteView edid() const { return edid_.view(); }
  const HdmiSinkCaps& sink() const { return sink_; }
  // After a detection that reported connected: the output runs scrambled and the sink has lost its scrambling bit, so the display device must do a full
  // disable and enable of the CRTC (a modeset).
  bool needs_retrain() const { return retrain_; }

  // --- Scrambling (12.7 pre-configure step 2): the display device calls this from its periodic work; after the start-up delay it reads the sink's
  // Scrambler_Status and writes TMDS_Config again until the sink reports scrambled data.
  void scrambling_poll();
  bool scrambling_enabled() const { return scrambling_; }
  bool scrambling_check_pending() const { return scramble_check_at_.has_value(); }

  // --- Infoframes (12.7): the frame into its slot, or the slot stopped.
  [[nodiscard]] HdmiStatus write_infoframe(const Infoframe& frame);
  [[nodiscard]] HdmiStatus stop_infoframe(uint8_t type);

  // --- CEC set-up done on every runtime resume (12.10): the logical address and the 40 kHz divider.
  void set_cec_address(uint8_t address);
  void update_cec_divider();

  // --- Audio (12.9; the stream itself is HdmiAudio). The rate of the audio clock: the HSM on BCM2835, `audio` on BCM2711/2712 (0 when unknown).
  uint64_t audio_clock_hz() const;
  // The pixel clock of the mode set by the last pre_configure (0 when none is).
  uint64_t pixel_clock_hz() const { return pixel_hz_; }
  // A stream is prepared at `sample_rate` with this audio infoframe: the encoder writes N/CTS now (when a mode is set) and again, with the infoframe,
  // after each enable of the output. `frame` null forgets the stream (shutdown).
  void set_audio(uint32_t sample_rate, const Infoframe* frame);
  uint32_t audio_rate() const { return audio_rate_; }
  // HDMI_CRP_CFG and HDMI_CTS_0/1 for the stream's rate and the current pixel clock; false without a mode or a stream.
  [[nodiscard]] bool write_audio_clock_regeneration();
  const driver::PlatformDevice& device() const { return device_; }

  HdmiRegs& regs() { return regs_; }
  HdmiPhy& phy() { return phy_; }

 private:
  bool bcm2835() const { return regs_.variant() == HdmiVariant::Bcm2835; }
  bool bcm2712() const { return regs_.variant() == HdmiVariant::Bcm2712Hdmi0 || regs_.variant() == HdmiVariant::Bcm2712Hdmi1; }
  [[nodiscard]] HdmiStatus resume();
  void suspend();
  [[nodiscard]] HdmiStatus reset();
  [[nodiscard]] HdmiStatus set_mode_clocks(uint64_t tmds_hz);
  void release_mode_clocks();
  [[nodiscard]] bool timings_fit(const DisplayMode& mode) const;
  void write_timings(const DisplayMode& mode);
  void write_csc();
  [[nodiscard]] HdmiStatus write_infoframes(const DisplayMode& mode);
  [[nodiscard]] HdmiStatus recenter_fifo();
  void scrambling_enable();
  void scrambling_disable();
  bool scdc_read(uint8_t offset, uint8_t* value);
  bool scdc_write(uint8_t offset, uint8_t value);
  bool scdc_set_tmds_config(bool scrambled);
  driver::ResourceStatus clock(const char* name, bool on);
  driver::ResourceStatus clock_rate(const char* name, uint64_t hertz);
  bool fail(HdmiStatus status) {
    status_ = status;
    return false;
  }

  HdmiRegs& regs_;
  driver::IResourceControl* resources_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  HdmiConfig config_;
  II2cBus* ddc_;
  IHotplugLine* hotplug_;
  HdmiPhy phy_;
  HdmiOutput output_;
  HdrMetadata hdr_;
  bool hdr_set_ = false;
  HdmiStatus status_ = HdmiStatus::Ok;
  uint32_t references_ = 0;
  bool mode_clocks_ = false;     // the pixel / BVB clocks of a mode are on (power_down turns them off)
  bool running_ = false;
  bool scrambling_ = false;      // the output (maybe) runs scrambled: the disable path clears it
  Optional<uint64_t> scramble_check_at_;
  uint64_t tmds_hz_ = 0;
  uint64_t pixel_hz_ = 0;
  uint32_t audio_rate_ = 0;      // the prepared audio stream's rate (0: none)
  Infoframe audio_frame_;
  ByteBuffer edid_;
  HdmiSinkCaps sink_;
  bool retrain_ = false;
};

}  // namespace hardware::vc4_display
