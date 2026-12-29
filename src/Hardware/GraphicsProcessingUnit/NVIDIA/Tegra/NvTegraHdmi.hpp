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

// The HDMI block of Tegra20-124 (docs/Hardware/Nvidia/Tegra.md 4.2, 5.6, 12.8, 12.10, 14.2, 15.1): a TMDS encoder of its own beside the legacy DCs. It
// owns its power (supplies "hdmi", "pll", "vdd", clock "hdmi", reset "hdmi"), the enable and disable sequences of 12.8 on the head it is given, the
// infoframes (AVI, audio, the stereo vendor frame through GENERIC), the audio set-up (N/CTS search, FS windows, the HDA ELD and AVAL registers) and the
// CODEC_SCRATCH0 interrupt through which the HDA codec announces a stream format.
//
//   NvTegraHdmi hdmi;
//   if (!hdmi.initialize(config)) ...                       // not the HDMI block of a Tegra20-124
//   dc.enable(mode, hdmi_dc_clock(pixel_hz), NvTegraDcOutput::Hdmi);
//   int error = hdmi.enable(dc, sink);                      // 12.8 enable sequence, steps 1-17
//   ...
//   hdmi.disable();                                         // 12.8 disable, before dc.disable()
//
// Thread safety: every call takes the block's mutex; the fast interrupt routine reads and writes INT_STATUS only and signals the deferred work, which takes
// the mutex to set the audio up again. Lock order: the block's mutex, then the head's (NvTegraDc::locked); the head never calls into the block.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraTables.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kHdmiAudioClockHz = 216'000'000;   // 12.8
inline constexpr uint32_t kHdmiRekey = 56;
inline constexpr uint32_t kHdmiEldBytes = 96;
inline constexpr uint32_t kHdmiAudioRates = 7;

// The per-chip constants of 12.8.
struct NvTegraHdmiChip {
  NvTegraSoc soc;
  ArrayView<const tables::HdmiTmds> tmds;
  uint32_t fuse_register;   // the word the fuse override value is ORed into
  uint32_t fuse_value;
  bool has_peak_current;    // SOR_IO_PEAK_CURRENT
  bool has_hda;             // audio from the HDA codec (SOR_AUDIO_* registers, CODEC_SCRATCH0); Tegra20: S/PDIF only
  bool has_hbr;             // SOR_AUDIO_SPARE0.HBR_ENABLE
};
// Null for a SoC without the HDMI block (Tegra210 and later); Tegra132 is Tegra124.
const NvTegraHdmiChip* hdmi_chip(NvTegraSoc soc);

// The TMDS row for a pixel clock: the first with pixel_hz <= max_pixel_hz (the last row has no limit, so there always is one).
const tables::HdmiTmds& hdmi_tmds(const NvTegraHdmiChip& chip, uint64_t pixel_hz);

// Audio clock regeneration (12.8): N, CTS and the HDA AVAL value. Empty when no N gives an integer AVAL, the rate or clock is 0, or a value does not fit
// its register (N - 1 in 20 bits, CTS in 24 bits).
struct NvTegraHdmiAcr {
  uint32_t n = 0, cts = 0, aval = 0;
};
[[nodiscard]] Optional<NvTegraHdmiAcr> hdmi_acr(uint32_t sample_rate_hz, uint64_t pixel_hz);

// The seven HDMI audio rates of 12.8 in the order of the AUDIO_FS registers and of their AVAL registers.
extern const uint32_t kHdmiAudioRateHz[kHdmiAudioRates];
// The index of a rate in kHdmiAudioRateHz; empty for any other rate.
[[nodiscard]] Optional<uint32_t> hdmi_audio_rate_index(uint32_t sample_rate_hz);
// HDMI_NV_PDISP_AUDIO_FS(i) for rate index i.
uint32_t hdmi_audio_fs(uint32_t index);
// HDMI_CTRL's MAX_AC_PACKET: (hsw + hbp + hfp - 56 - 18) / 32, 0 when the blanking is shorter than 74 pixels, at most 31 (the field).
uint32_t hdmi_max_ac_packet(const NvTegraMode& mode);
// The start of H_PULSE2 (12.8 step 4): 1 + hsync width + back porch - 10; empty when that is below 0.
[[nodiscard]] Optional<uint32_t> hdmi_pulse2_start(const NvTegraMode& mode);
// SOR_REFCLK for a clock of `hz`: div82 = hz / 1 MHz * 4, DIV_INT(div82 >> 2) | DIV_FRAC(div82).
uint32_t hdmi_refclk(uint64_t hz);
// What the head is asked for (12.6): DC clock = pixel clock, shift divider 0; the parent (PLL_D) at the pixel clock.
NvTegraDcClock hdmi_dc_clock(uint64_t pixel_hz);

// Where the audio comes from (12.8 audio step 1).
enum class NvTegraHdmiAudioSource : uint8_t { Auto, Spdif, Hda };

// The sink the block drives.
struct NvTegraHdmiSink {
  NvTegraMode mode;
  bool dvi = false;              // the sink is DVI (no HDMI vendor block): no infoframes, no audio, HDMI_CTRL without ENABLE
  bool stereo = false;           // a frame-packing 3D mode: the HDMI vendor-specific infoframe goes out through GENERIC
  uint8_t picture_aspect = 0;    // for the AVI infoframe: 0 the CEA mode's, 1 4:3, 2 16:9
  uint8_t eld[kHdmiEldBytes] = {};
  uint32_t eld_size = 0;         // bytes of `eld` that are the sink's ELD (at most 96; the rest is written as 0)
};

class NvTegraHdmi {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;
    driver::IRegisterSpace* registers = nullptr;
    driver::IResourceControl* resources = nullptr;   // null: the power is the firmware's
    driver::ITimeSource* time = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // null or a line that cannot be attached: CODEC_SCRATCH0 is seen by poll()
    uint32_t interrupt_number = 0;
    bool has_interrupt = false, interrupt_level = true, interrupt_active_high = true;
    NvTegraHdmiAudioSource audio_source = NvTegraHdmiAudioSource::Auto;
  };

  NvTegraHdmi() = default;
  ~NvTegraHdmi();
  NvTegraHdmi(const NvTegraHdmi&) = delete;
  NvTegraHdmi& operator=(const NvTegraHdmi&) = delete;

  // False (nothing touched) when the configuration lacks what the block needs or the SoC has no HDMI block.
  [[nodiscard]] bool initialize(const Config& config);
  bool initialized() const { return initialized_; }

  // 12.8 enable on an enabled legacy head driving NvTegraDcOutput::Hdmi. -EINVAL: nvdisplay head, head not enabled, mode the block cannot send;
  // -EBUSY: already enabled; -EIO: a clock, reset or supply refused; -ETIMEDOUT: SOR_PWR did not take the new setting.
  [[nodiscard]] int enable(NvTegraDc& dc, const NvTegraHdmiSink& sink);
  // 12.8 disable (the head stays enabled; disable it afterwards).
  [[nodiscard]] int disable();
  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }

  // Tegra20's hdmi-codec hw_params (12.8 audio step 1): the S/PDIF stream's rate and channels. Sets the audio up again on a running HDMI sink.
  // -EOPNOTSUPP on the HDA chips (the codec scratch register gives the format there), -EINVAL for a rate of 0 or channels outside 1..8.
  [[nodiscard]] int set_audio_params(uint32_t sample_rate_hz, uint32_t channels);
  // The audio state: the sample rate and channels last set or announced, and whether audio is being sent (GENERIC_CTRL_AUDIO).
  uint32_t sample_rate() const { return sample_rate_; }
  uint32_t channels() const { return channels_; }
  bool audio_enabled() const { return audio_on_; }
  // Whether the sink is driven as DVI (asked for, or audio setup failed: 12.8 step 8).
  bool dvi() const { return dvi_; }

  // Without an attached line: reads and clears INT_STATUS, and runs the deferred work (both are harmless with one).
  void poll();
  bool interrupt_driven() const { return attached_; }
  uint64_t scratch_events() const { return __atomic_load_n(&scratch_events_, __ATOMIC_ACQUIRE); }

  // System sleep: an enabled block is disabled and powered down; resume() enables it again on the same head with the same sink.
  void suspend();
  [[nodiscard]] int resume();

  const NvTegraHdmiChip& chip() const { return *chip_; }
  const char* status() const { return status_.c_str(); }

 private:
  static bool interrupt_routine(void* context);
  static void work_routine(void* context);
  bool acknowledge();
  void service();
  // (mutex_ held)
  [[nodiscard]] int power_up();
  void power_down();
  [[nodiscard]] int resource_error(const char* what, StringView name, driver::ResourceStatus status);
  [[nodiscard]] int program(NvTegraDc& dc);
  [[nodiscard]] int setup_audio();
  void enable_audio();
  void start_audio();
  void disable_audio();
  void write_eld();
  void write_infoframe(uint32_t header, const NvTegraInfoframe& frame, uint32_t max_subpacks);
  void program_tmds();
  void disable_infoframes();
  void attach_interrupt();
  void detach_interrupt();
  uint32_t read(uint32_t word);
  void write(uint32_t word, uint32_t value);
  void fail(const char* step);

  Config config_;
  const NvTegraHdmiChip* chip_ = nullptr;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  driver::DeferredWork work_;
  bool work_started_ = false;
  bool powered_ = false;          // read by the fast routine
  bool enabled_ = false;
  bool sleeping_ = false;
  bool resume_enabled_ = false;
  bool attached_ = false;
  bool dvi_ = false;
  bool audio_on_ = false;
  bool scratch_pending_ = false;  // set by the fast routine
  bool supplies_on_[3] = {};
  uint32_t sample_rate_ = 0;
  uint32_t channels_ = 2;         // Tegra20's codec default (12.8)
  uint64_t pixel_hz_ = 0;
  uint64_t scratch_events_ = 0;
  NvTegraDc* dc_ = nullptr;
  NvTegraHdmiSink sink_;
  FixedString<96> status_;
};

}  // namespace hardware::nv_tegra
