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

// The SOR (serial output resource) of Tegra124-194 (docs/Hardware/Nvidia/Tegra.md 4.2, 5.5, 6.3, 12.6, 12.10, 12.11, 15.1, 15.6, 16): HDMI (with the
// HDMI 2.0 scrambling through SCDC) on Tegra210 SOR1 and Tegra186/194, DisplayPort and eDP (sink probe, link choice, termination calibration, link
// training with rate fallback, transfer unit) on every SOR, the eDP backlight PWM, HDMI audio from the HDA codec, CRC capture and the pad clock mux.
// Its arithmetic and tables are NvTegraSorMath.
//
//   NvTegraSor sor;
//   if (!sor.initialize(config) || sor.start() != 0) ...    // 15.1 init: reset, clock, supplies, "safe" and "dp"
//   dc.enable(mode, sor_dc_clock(pixel_hz), NvTegraDcOutput::Sor);
//   int error = sor.enable_hdmi(dc, sink);                   // or enable_dp(dc, dp_sink)
//   ...
//   sor.disable();                                           // before dc.disable()
//
// Errors are negative errno values (uapi_err): -EINVAL for a mode or sink the SOR cannot drive, -ERANGE for a DP mode no link carries, -EBUSY when an
// output is already enabled, -EIO when a clock, reset, supply, pad or the sink refused, -ETIMEDOUT when the SOR did not take a sequence.
//
// Thread safety: every call takes the SOR's mutex; the fast interrupt routine reads and writes SOR_INT_STATUS only and signals the deferred work, which
// takes the mutex to set the audio up. Lock order: the SOR's mutex, then the head's (NvTegraDc::locked); the head never calls into the SOR.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSorMath.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kSorEldBytes = 96;
inline constexpr uint32_t kSorLanes = 4;
inline constexpr uint32_t kSorXbarLanes = 5;
inline constexpr uint32_t kSorRekey = 0x38;                       // 12.11 HDMI step 19
inline constexpr uint32_t kSorSequenceTimeoutUs = 250'000;         // every SOR poll of 12.11 (and of 16 for the lane sequencer)
inline constexpr uint32_t kSorCrcTimeoutUs = 100'000;
inline constexpr uint64_t kSorScdcRecheckUs = 5'000'000;           // HDMI 2.0: the sink's scrambling status every 5 s
inline constexpr uint32_t kSorPwmPeriod = 0x400;                   // eDP backlight: period and duty cycle (100 %)
inline constexpr uint32_t kSorTrainingAttempts = 4;                // clock recovery and channel equalisation each
// SCDC (HDMI 2.0 specification 10.4, not in the document): the sink's status and control data channel on DDC address 0x54; TMDS_CONFIG (0x20) bit 1
// TMDS_BIT_CLOCK_RATIO (1/40), bit 0 SCRAMBLING_ENABLE; SCRAMBLER_STATUS (0x21) bit 0 SCRAMBLING_STATUS.
inline constexpr uint8_t kScdcAddress = 0x54, kScdcTmdsConfig = 0x20, kScdcScramblerStatus = 0x21;
inline constexpr uint8_t kScdcClockRatio40 = 0x02, kScdcScramblingEnable = 0x01, kScdcScramblingStatus = 0x01;

// The per-SoC SOR constants of 5.5.
struct NvTegraSorChip {
  NvTegraSoc soc;
  bool sor1;            // Tegra210: the "sor1" instance (HDMI and audio); false for every other row
  bool lvds, hdmi, dp, audio, hdcp, nvdisplay;
  uint8_t lane_map[kSorLanes];          // DP lane -> register byte (and PD_TXD / CM_TXD bit)
  uint8_t xbar[kSorXbarLanes];          // crossbar default (`nvidia,xbar-cfg` overrides it)
};
// Null for a SoC without a SOR (Tegra20-114, Tegra234/264: the DCE owns those, D16). Tegra210 has two rows: `sor1` picks the HDMI one.
const NvTegraSorChip* sor_chip(NvTegraSoc soc, bool sor1);

// The registers of 5.5 that move on Tegra186/194; the rest keep the offsets of Tegra.DisplayRegisters.md.
struct NvTegraSorLayout {
  uint32_t head_state0 = 0;     // HEAD_STATE0 of pipe 0
  uint32_t head_state_stride = 0;   // from HEAD_STATEn to HEAD_STATEn+1 (each has one word per pipe)
  uint32_t pll0 = 0, pll1 = 0, pll2 = 0, pll3 = 0;
  uint32_t pll4 = 0;            // 0: none (Tegra124-210)
  uint32_t padctl0 = 0, padctl2 = 0;
  // HEAD_STATEn for `pipe`.
  uint32_t head_state(uint32_t n, uint32_t pipe) const { return head_state0 + n * head_state_stride + pipe; }
};
NvTegraSorLayout sor_layout(NvTegraSoc soc);

// What the head is asked for (12.6): DC clock = pixel clock, shift divider 0; the parent at the pixel clock.
NvTegraDcClock sor_dc_clock(uint64_t pixel_hz);

// The clock-parent switches of 12.11 and 15.6 ("safe", "pad", "parent"). IResourceControl cannot select a parent (integration request R7); the
// platform hands this to the SOR. ResourceStatus::Unsupported: the firmware owns the mux and leaves it as needed.
class INvTegraClockParents {
 public:
  [[nodiscard]] virtual driver::ResourceStatus set_parent(const driver::PlatformDevice& device, StringView clock, StringView parent) = 0;

 protected:
  INvTegraClockParents() = default;
  ~INvTegraClockParents() = default;
};

// The SOR's AUX channel (the DPAUX block of 12.12): the DPCD, plus the pad switched to AUX for DP and back off at the end.
class INvTegraSorAux : public IDpcdAux {
 public:
  [[nodiscard]] virtual int aux_enable() = 0;   // the pad in AUX mode and powered
  virtual void aux_disable() = 0;               // the pad powered down

 protected:
  INvTegraSorAux() = default;
  ~INvTegraSorAux() = default;
};

// An eDP panel on the SOR (drm_panel): its power and backlight around the link.
class INvTegraSorPanel {
 public:
  [[nodiscard]] virtual int prepare() = 0;
  [[nodiscard]] virtual int enable() = 0;
  virtual void disable() = 0;
  virtual void unprepare() = 0;

 protected:
  INvTegraSorPanel() = default;
  ~INvTegraSorPanel() = default;
};

// What the SOR drives (12.11 "connector type", 12.14): no AUX channel: HDMI, or LVDS with a panel; AUX with a panel: eDP; otherwise DP.
enum class NvTegraSorConnector : uint8_t { Hdmi, Dp, Edp, Lvds };

struct NvTegraSorHdmiSink {
  NvTegraMode mode;
  uint32_t bpc = 8;
  bool scdc = false;              // the sink has SCDC (HF-VSDB SCDC_Present): required from 340 MHz on
  uint8_t picture_aspect = 0;     // AVI infoframe: 0 the CEA mode's, 1 4:3, 2 16:9
  uint8_t eld[kSorEldBytes] = {};
  uint32_t eld_size = 0;
  uint64_t output_lut = 0;        // nvdisplay: the head's output LUT (12.11 HDMI step 27); required there
};

struct NvTegraSorDpSink {
  NvTegraMode mode;
  uint32_t bpc = 8;
  uint64_t output_lut = 0;        // nvdisplay: as above
};

// An LVDS panel on the Tegra124/132 SOR (12.14): link A only, 18-bit (6 bpc) or 24-bit (8 bpc).
struct NvTegraSorLvdsSink {
  NvTegraMode mode;
  uint32_t bpc = 8;
  bool fourth_pair = false;    // an 18-bit panel that uses data pair A3 anyway (24-bit panels always do)
};

// SOR_LVDS for a sink (12.14 step 8): link A active, UPPER, link B (clock and data) powered down, A0-A2 on, A3 on unless 18-bit without the pair.
uint32_t sor_lvds_value(const NvTegraSorLvdsSink& sink);

// The DP link as the last enable found it.
struct NvTegraSorDpLink {
  Dpcd::Capabilities caps;
  bool edp = false;                    // EDP_DPCD_REV 0-3 read (the sink advertised alternate scrambler reset): PANEL_INTERNAL
  uint8_t edp_revision = 0;            // 0x11-0x14, 0 when not eDP
  uint32_t max_rate_khz = 0;           // the highest rate the SOR and the sink share (RBR, HBR, HBR2)
  uint32_t lanes = 0, rate_khz = 0;    // the link in use
  bool trained = false;
  uint32_t clock_recovery_reads = 0, channel_eq_reads = 0, downgrades = 0;
  uint8_t swing[kSorLanes] = {}, pre_emphasis[kSorLanes] = {}, post_cursor[kSorLanes] = {};   // the levels the lanes ended with
  NvTegraDpTu tu;
};

class NvTegraSor {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;
    bool sor1 = false;                               // Tegra210 `nvidia,tegra210-sor1`
    Optional<uint32_t> index;                        // nvdisplay: `nvidia,interface`; else 0 ("sor") or 1 ("sor1")
    bool has_xbar = false;                           // `nvidia,xbar-cfg`
    uint8_t xbar[kSorXbarLanes] = {};
    driver::IRegisterSpace* registers = nullptr;
    driver::IResourceControl* resources = nullptr;   // null: the power is the firmware's
    INvTegraClockParents* parents = nullptr;         // null: the parents are left as the firmware set them (R7)
    driver::ITimeSource* time = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // null or a line that cannot be attached: the codec scratch is seen by poll()
    uint32_t interrupt_number = 0;
    bool has_interrupt = false, interrupt_level = true, interrupt_active_high = true;
    INvTegraSorAux* aux = nullptr;                   // the DPAUX channel; null: an HDMI connector
    INvTegraSorPanel* panel = nullptr;               // with `aux`: eDP
    II2cBus* ddc = nullptr;                          // HDMI: the DDC bus (SCDC)
  };

  NvTegraSor() = default;
  ~NvTegraSor();
  NvTegraSor(const NvTegraSor&) = delete;
  NvTegraSor& operator=(const NvTegraSor&) = delete;

  // False (nothing touched) when the configuration lacks what the SOR needs, the SoC has no SOR or the index is out of range.
  [[nodiscard]] bool initialize(const Config& config);
  bool initialized() const { return initialized_; }

  // 15.1 init: reset asserted, clock on, 1-3 ms, reset released; the supplies "avdd-io-hdmi-dp" and "vdd-hdmi-dp-pll"; "safe" and "dp" on. -EIO (undone).
  [[nodiscard]] int start();
  void stop();
  bool started() const { return started_; }

  NvTegraSorConnector connector() const;

  // 12.11 HDMI enable on an enabled head driving NvTegraDcOutput::Sor. -EINVAL: no HDMI on this SOR, a DP connector, a mode without production
  // settings or (from 340 MHz) a sink without SCDC, nvdisplay without an output LUT; -EBUSY: already enabled.
  [[nodiscard]] int enable_hdmi(NvTegraDc& dc, const NvTegraSorHdmiSink& sink);
  // 12.11 DP/eDP enable. -ERANGE: no link of the sink carries the mode; -EIO: the sink's DPCD could not be read or the panel refused.
  [[nodiscard]] int enable_dp(NvTegraDc& dc, const NvTegraSorDpSink& sink);
  // 12.14 LVDS enable (Tegra124/132, a panel and no AUX channel) on an enabled legacy head driving NvTegraDcOutput::Sor. -EINVAL: no LVDS on this
  // SOR, another connector, an nvdisplay head, a depth other than 6 or 8 bpc, a mode the head timing cannot hold; -EIO: the panel refused.
  [[nodiscard]] int enable_lvds(NvTegraDc& dc, const NvTegraSorLvdsSink& sink);
  // The disable sequence of the enabled protocol (12.11). The head stays enabled; disable it afterwards.
  [[nodiscard]] int disable();
  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }
  bool hdmi() const { return hdmi_; }
  bool lvds() const { return lvds_; }
  const NvTegraSorDpLink& dp_link() const { return link_; }
  bool scrambling() const { return scrambling_; }

  // 12.11 CRC: the CRC of the next frame from SOR_CRCB. -ETIMEDOUT when CRCA.VALID did not come within 100 ms, -EINVAL when not enabled.
  [[nodiscard]] int read_crc(uint32_t* crc);

  // 12.11 pad clock mux (sorN_pad_clkout): parent 0 (pll_d_out0 / pll_d2_out0) writes DP_CLK_SEL SINGLE_PCLK, parent 1 (pll_dp) SINGLE_DPCLK.
  [[nodiscard]] int set_pad_clock_parent(uint32_t parent);
  [[nodiscard]] Optional<uint32_t> pad_clock_parent();

  // HDMI audio (12.11): the format the codec announced and whether audio is sent.
  uint32_t sample_rate() const { return sample_rate_; }
  uint32_t channels() const { return channels_; }
  bool audio_enabled() const { return audio_on_; }
  uint64_t scratch_events() const { return __atomic_load_n(&scratch_events_, __ATOMIC_ACQUIRE); }

  // Without an attached line: reads and clears SOR_INT_STATUS; runs the deferred audio work; every 5 s rechecks the sink's scrambling and sets it up
  // again if the sink lost it (HDMI 2.0).
  void poll();
  bool interrupt_driven() const { return attached_; }
  uint64_t scdc_redone() const { return scdc_redone_; }

  // System sleep: an enabled output is disabled and the SOR powered down; resume() enables it again on the same head with the same sink.
  void suspend();
  [[nodiscard]] int resume();

  const NvTegraSorChip& chip() const { return *chip_; }
  const NvTegraSorLayout& layout() const { return layout_; }
  uint32_t index() const { return index_; }
  const char* status() const { return status_.c_str(); }

 private:
  static bool interrupt_routine(void* context);
  static void work_routine(void* context);
  bool acknowledge();
  void service();
  // (mutex_ held)
  uint32_t read(uint32_t word);
  void write(uint32_t word, uint32_t value);
  void update(uint32_t word, uint32_t mask, uint32_t value);
  [[nodiscard]] bool wait_for(uint32_t word, uint32_t mask, uint32_t expected, uint32_t interval_us, uint32_t timeout_us);
  void fail(const char* step);
  [[nodiscard]] int resource_error(const char* what, StringView name, driver::ResourceStatus status);
  [[nodiscard]] int runtime_resume();
  void runtime_suspend();
  [[nodiscard]] int set_parent(StringView clock, StringView parent);
  [[nodiscard]] int io_pad(bool on);
  [[nodiscard]] int hdmi_supply(bool on);
  void state_update();
  void super_update();
  [[nodiscard]] int attach();
  [[nodiscard]] int wake_up();
  [[nodiscard]] int detach();
  [[nodiscard]] int power_up();
  [[nodiscard]] int power_down();
  void program_xbar();
  void program_head_state(const NvTegraMode& mode, uint32_t bpc, uint32_t protocol);
  [[nodiscard]] int lane_sequence(bool up, uint32_t delay, uint32_t interval_us);
  [[nodiscard]] int dc_colour(NvTegraDc& dc, uint64_t lut, uint32_t bpc);
  [[nodiscard]] int dc_output(NvTegraDc& dc, bool on, uint32_t protocol);
  // HDMI
  [[nodiscard]] int hdmi_program(NvTegraDc& dc);
  void write_infoframe(uint32_t ctrl, uint32_t header, const NvTegraInfoframe& frame, uint32_t subpacks);
  void disable_infoframe(uint32_t ctrl);
  [[nodiscard]] int scdc_start();
  void scdc_stop();
  [[nodiscard]] bool scdc_write(uint8_t offset, uint8_t value);
  [[nodiscard]] bool scdc_read(uint8_t offset, uint8_t* value);
  void audio_prepare();
  void audio_unprepare();
  void audio_enable();
  void audio_disable();
  void attach_interrupt();
  void detach_interrupt();
  // DP
  [[nodiscard]] int dp_probe();
  [[nodiscard]] int dp_program(NvTegraDc& dc);
  void dp_calibrate_termination();
  [[nodiscard]] int dp_configure(uint32_t lanes, uint32_t rate_khz);
  [[nodiscard]] int dp_apply(uint32_t lanes, uint32_t rate_khz, uint8_t pattern);
  [[nodiscard]] bool dp_train();
  [[nodiscard]] int dp_try(uint32_t lanes, uint32_t rate_khz);
  [[nodiscard]] int dp_pwm();
  [[nodiscard]] int disable_locked();
  [[nodiscard]] int hdmi_disable();
  [[nodiscard]] int dp_disable();
  // LVDS
  [[nodiscard]] int lvds_program(NvTegraDc& dc);
  [[nodiscard]] int lvds_attach();
  [[nodiscard]] int lvds_disable();

  Config config_;
  const NvTegraSorChip* chip_ = nullptr;
  NvTegraSorLayout layout_;
  Optional<NvTegraSorDriveTables> drive_;
  uint32_t index_ = 0;
  uint8_t xbar_[kSorXbarLanes] = {};
  bool initialized_ = false;
  kernel::Mutex mutex_;
  driver::DeferredWork work_;
  bool work_started_ = false;
  bool started_ = false;
  bool powered_ = false;          // read by the fast routine
  bool enabled_ = false;
  bool hdmi_ = false;
  bool lvds_ = false;
  bool sleeping_ = false;
  bool resume_enabled_ = false;
  bool attached_ = false;
  bool pad_on_ = false;
  bool hdmi_supply_on_ = false;
  bool aux_on_ = false;
  bool panel_prepared_ = false, panel_enabled_ = false;
  bool scrambling_ = false;
  bool audio_on_ = false;
  bool scratch_pending_ = false;  // set by the fast routine
  bool supplies_on_[2] = {};
  uint32_t sample_rate_ = 0;
  uint32_t channels_ = 0;
  uint64_t scratch_events_ = 0;
  uint64_t scdc_checked_us_ = 0;
  uint64_t scdc_redone_ = 0;
  NvTegraDc* dc_ = nullptr;
  NvTegraSorHdmiSink hdmi_sink_;
  NvTegraSorDpSink dp_sink_;
  NvTegraSorLvdsSink lvds_sink_;
  NvTegraSorDpLink link_;
  // The training requests of the lanes in use (levels 0..3).
  uint8_t vs_[kSorLanes] = {}, pe_[kSorLanes] = {}, pc_[kSorLanes] = {};
  FixedString<96> status_;
};

}  // namespace hardware::nv_tegra
