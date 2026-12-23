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

// The sink side of HDMI 2.0 and 2.1 over the status and control data channel (SCDC, I2C address 0x54): the TMDS configuration that goes
// with the source's scrambling register (docs/Hardware/Nvidia/DisplayEvo.md 12.8.2 "the sink's SCDC registers are set over I2C by the
// client"), and the HDMI 2.1 fixed-rate link training of 12.18.3, whose transmitter half (FRL_LINKCTL, FRL_TPG, the clock manager's FRL
// mode) is GSP-RM's and is reached through INvEvoFrlLink.
//
// The SCDC registers used: 0x01 sink version, 0x02 source version, 0x10 update flags 0, 0x20 TMDS configuration (bit 1 TMDS bit clock
// ratio 1/40, bit 0 scrambling enable), 0x21 scrambler status (bit 0), 0x31 FRL configuration 1, 0x35 source test configuration, 0x40
// status flags, 0x41 and 0x42 the per-lane pattern requests. 0x20 and 0x21 are the HDMI 2.0 ones (Linux drm_scdc.h, which section 2 of the
// document lists as the source of the SCDC map); the rest are in 12.18.3.
//
// Locking: one caller at a time per bus; the training sleeps (2 ms polls), so it runs from a context that can.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

namespace scdc {
inline constexpr uint8_t kAddress = 0x54;
inline constexpr uint8_t kSinkVersion = 0x01, kSourceVersion = 0x02, kUpdate0 = 0x10, kTmdsConfig = 0x20, kScramblerStatus = 0x21;
inline constexpr uint8_t kConfig1 = 0x31, kSourceTest = 0x35, kStatusFlags0 = 0x40, kLaneRequest01 = 0x41, kLaneRequest23 = 0x42;
// 0x10
inline constexpr uint8_t kSourceTestUpdate = 1u << 3, kFrlStart = 1u << 4, kFltUpdate = 1u << 5;
// 0x20, 0x21
inline constexpr uint8_t kScramblingEnable = 1u << 0, kBitClockRatio40 = 1u << 1, kScramblingStatus = 1u << 0;
// 0x35
inline constexpr uint8_t kTxFfePreShoot = 1u << 1, kTxFfeDeEmphasis = 1u << 2, kNoFfe = 1u << 3, kFltNoTimeout = 1u << 5;
inline constexpr uint8_t kDscFrlMax = 1u << 6, kFrlMax = 1u << 7;
// 0x40
inline constexpr uint8_t kFltReady = 1u << 6;
// Lane requests (4 bits per lane)
inline constexpr uint8_t kRequestDone = 0x0, kRequestHold = 0x3, kRequestNextFfe = 0xe, kRequestLowerRate = 0xf;
}  // namespace scdc

// FRL rate codes of 12.18.1 (the SCDC FRL_Rate, the sink's Max_FRL_Rate, RM's rate).
inline constexpr uint8_t kNvEvoFrlOff = 0, kNvEvoFrlMaxRate = 6;
// Lanes of a rate: 3 for codes 1 and 2, 4 from code 3; 0 for FRL off.
constexpr uint32_t nv_evo_frl_lanes(uint8_t rate) { return rate == 0 ? 0u : rate <= 2 ? 3u : 4u; }
// Per-lane rate in Gbit/s (3, 6, 6, 8, 10, 12); a sink code of 7 to 15 is taken as 12 (12.18.1).
constexpr uint32_t nv_evo_frl_gbps(uint8_t rate) {
  constexpr uint8_t kGbps[] = {0, 3, 6, 6, 8, 10, 12};
  return kGbps[rate < kNvEvoFrlMaxRate ? rate : kNvEvoFrlMaxRate];
}

class NvEvoScdc {
 public:
  explicit NvEvoScdc(hardware::II2cBus& bus) : bus_(bus) {}

  // One register: a write of the offset, a repeated start, a read; or a write of the offset and the value. NoDevice when the sink does not
  // answer (no SCDC, or the transfer failed).
  [[nodiscard]] NvEvoStatus read(uint8_t offset, uint8_t& value);
  [[nodiscard]] NvEvoStatus read(uint8_t offset, ByteView values);
  [[nodiscard]] NvEvoStatus write(uint8_t offset, uint8_t value);

  // TMDS configuration (0x20): bit clock ratio 1/40 and scrambling, read-modify-write so that the reserved bits are kept.
  [[nodiscard]] NvEvoStatus set_tmds_config(bool bit_clock_ratio_40, bool scrambling);
  [[nodiscard]] NvEvoStatus scrambling_status(bool& scrambled);

 private:
  hardware::II2cBus& bus_;
};

// The HDMI 2.0 scrambling set-up of a TMDS mode (12.8.2): the sink's TMDS configuration first (when `sink` is given; a sink without SCDC
// has none), then the SOR's scrambling register. High speed is a pixel clock above 340 MHz; scrambling is on for high speed or when the
// sink asks for low-rate scrambling. A high-speed mode needs a sink with SCDC: BadArgument without one.
[[nodiscard]] NvEvoStatus nv_evo_hdmi_scrambling(NvEvoHdmi& hdmi, NvEvoScdc* sink, uint32_t sor, uint32_t pixel_khz, bool low_rate_scrambling);

// The transmitter half of FRL training (12.18.3), GSP-RM's on every chip that has FRL (GA102+): the family unit implements it with
// NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_FRL_CONFIG and the related controls (GspRm.md).
class INvEvoFrlLink {
 public:
  struct Patterns {
    uint8_t lane[4] = {0, 0, 0, 0};   // LTP 1 to 8 per lane; lane 3 is unused at 3-lane rates
  };
  // Sets the transmitter to rate code `rate` (0: FRL off), sending no pattern yet.
  [[nodiscard]] virtual NvEvoStatus frl_rate(uint8_t rate) = 0;
  [[nodiscard]] virtual NvEvoStatus frl_patterns(const Patterns& patterns) = 0;
  // The TxFFE level of every lane (0 to the number of levels announced in 0x31).
  [[nodiscard]] virtual NvEvoStatus frl_ffe(uint32_t level) = 0;
  // Training passed and the sink set FRL_START: start sending video.
  [[nodiscard]] virtual NvEvoStatus frl_start() = 0;

 protected:
  INvEvoFrlLink() = default;
  ~INvEvoFrlLink() = default;
};

// The sink-side HDMI 2.1 link training of 12.18.3 over SCDC, driving the transmitter through INvEvoFrlLink.
class NvEvoFrlTrainer {
 public:
  static constexpr uint64_t kPollUs = 2000;                 // 2 ms polling period
  static constexpr uint64_t kReadyTimeoutUs = 220'000;      // FLT_READY (amdgpu's 220 ms)
  static constexpr uint64_t kTrainingTimeoutUs = 220'000;   // the 200 ms training timer, stretched as amdgpu does
  static constexpr uint64_t kStartTimeoutUs = 200'000;      // FRL_START after training
  static constexpr uint32_t kTimeoutRetries = 3;
  static constexpr uint64_t kRetryPauseUs = 200'000;
  static constexpr uint32_t kMaxFfeLevels = 3;              // up to 3 levels at rates of 12 Gbit/s and below

  NvEvoFrlTrainer(NvEvoScdc& sink, INvEvoFrlLink& link, driver::ITimeSource& time) : sink_(sink), link_(link), time_(time) {}

  // Trains from `max_rate` (a sink code; 7 to 15 is taken as 6) downward: at each rate the steps of 12.18.3, three more tries after a
  // timeout with a 200 ms pause, the next lower rate when a lane asks for it. `ffe_levels` is announced in 0x31 (at most 3). `rate` is
  // the trained rate. Unsupported when the sink version is 0 (no FRL); TrainingFailed when no rate trained or the retries timed out;
  // BadArgument for a max_rate of 0; NoDevice for an SCDC transfer that failed; a link error is passed up.
  [[nodiscard]] NvEvoStatus train(uint8_t max_rate, uint32_t ffe_levels, uint8_t& rate);
  // FRL off: FRL_Rate 0 on the sink and the transmitter.
  [[nodiscard]] NvEvoStatus stop();

  // What the last train() saw (for diagnostics and tests).
  uint32_t attempts() const { return attempts_; }
  uint32_t ffe_level() const { return ffe_level_; }

 private:
  enum class Outcome : uint8_t { Trained, LowerRate, TimedOut };
  [[nodiscard]] NvEvoStatus attempt(uint8_t rate, uint32_t ffe_levels, Outcome& outcome);
  [[nodiscard]] NvEvoStatus clear_rate();

  NvEvoScdc& sink_;
  INvEvoFrlLink& link_;
  driver::ITimeSource& time_;
  uint32_t attempts_ = 0;
  uint32_t ffe_level_ = 0;
};

}  // namespace hardware::nv_evo
