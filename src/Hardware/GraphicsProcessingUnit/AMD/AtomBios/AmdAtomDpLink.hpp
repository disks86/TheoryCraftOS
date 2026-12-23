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

// DisplayPort link configuration and training through the ATOM tables (docs/Hardware/AMD/AtomBios.md 12.8):
//   - the link rate and lane count of a mode (`dp_link_config`), the NUTMEG and DP 1.2 rules;
//   - the sink type through DPEncoderService, the panel mode and its setup;
//   - standard DP 1.1/1.2 training: sink power, downspread, lane count and rate, clock recovery with pattern 1, channel equalization with
//     pattern 2 or 3, then training complete. The encoder commands and the voltage-swing / pre-emphasis setup go through
//     IAtomDpTrainingHw (AtomDigTrainingHw runs them on DIGxEncoderControl and TransmitterControl), the DPCD through IAtomDpcd
//     (AtomAuxDpcd runs it on ProcessAuxChannelTransaction).
// The DPCD addresses and bit layouts are those of the DisplayPort standard (DPCD revision 1.1/1.2).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_atom {

namespace dpcd {
inline constexpr uint32_t kRevision = 0x000;
inline constexpr uint32_t kMaxLinkRate = 0x001;
inline constexpr uint32_t kMaxLaneCount = 0x002;           // bits 4:0 lanes, bit 6 TPS3 supported, bit 7 enhanced framing
inline constexpr uint32_t kMaxDownspread = 0x003;          // bit 0: 0.5% downspread supported
inline constexpr uint32_t kEdpConfigurationCap = 0x00D;
inline constexpr uint32_t kTrainingAuxReadInterval = 0x00E;
inline constexpr uint32_t kCapsBytes = 0x00F;              // receiver capability bytes read before training
inline constexpr uint32_t kLinkBwSet = 0x100;
inline constexpr uint32_t kLaneCountSet = 0x101;
inline constexpr uint32_t kTrainingPatternSet = 0x102;
inline constexpr uint32_t kTrainingLane0Set = 0x103;
inline constexpr uint32_t kDownspreadCtrl = 0x107;
inline constexpr uint32_t kEdpConfigurationSet = 0x10A;
inline constexpr uint32_t kLane01Status = 0x202;           // 0x202-0x207: lane status, alignment, adjust requests
inline constexpr uint32_t kLinkStatusBytes = 6;
inline constexpr uint32_t kSetPower = 0x600;

inline constexpr uint8_t kEnhancedFraming = 0x80;
inline constexpr uint8_t kTps3Supported = 0x40;
inline constexpr uint8_t kSpreadAmp0_5 = 0x10;
inline constexpr uint8_t kPowerD0 = 1, kPowerD3 = 2;
inline constexpr uint8_t kLaneCrDone = 0x1, kLaneChannelEqDone = 0x2, kLaneSymbolLocked = 0x4;
inline constexpr uint8_t kInterlaneAlignDone = 0x1;
inline constexpr uint8_t kSwingMask = 0x3, kMaxSwingReached = 0x4, kPreEmphasisShift = 3, kMaxPreEmphasisReached = 0x20;
}  // namespace dpcd

// ---------------------------------------------------------------------------------------------------------------------------------------
// DPCD access

class IAtomDpcd {
 public:
  [[nodiscard]] virtual AtomError read(uint32_t address, ByteView out) = 0;
  [[nodiscard]] virtual AtomError write(uint32_t address, ConstByteView data) = 0;

 protected:
  IAtomDpcd() = default;
  ~IAtomDpcd() = default;
};

// Native AUX reads and writes over ProcessAuxChannelTransaction (12.6), in pieces of at most 16 bytes. A DEFER reply is retried (the
// DisplayPort standard asks a source to retry at least seven times) after 400 us; NACK, a short read, an AUX timeout or error, and DEFER after
// the retries are AuxFailed.
class AtomAuxDpcd final : public IAtomDpcd {
 public:
  static constexpr uint32_t kDeferRetries = 7;
  static constexpr uint32_t kDeferDelayUs = 400;
  static constexpr uint8_t kNativeWrite = 0x8, kNativeRead = 0x9;
  AtomAuxDpcd(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, driver::ITimeSource& time, uint8_t channel_id, uint8_t hpd_pin)
      : interpreter_(interpreter), image_(image), time_(time), channel_id_(channel_id), hpd_pin_(hpd_pin) {}
  [[nodiscard]] AtomError read(uint32_t address, ByteView out) override;
  [[nodiscard]] AtomError write(uint32_t address, ConstByteView data) override;

 private:
  AtomError transfer(AtomAuxTransaction& transaction, ByteView reply_data);
  AmdAtomInterpreter& interpreter_;
  const AmdAtomImage& image_;
  driver::ITimeSource& time_;
  uint8_t channel_id_, hpd_pin_;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// Link configuration, sink type, panel mode

struct AtomDpLinkConfig {
  uint32_t rate_khz = 0;   // 162000, 270000 or 540000
  uint8_t lanes = 0;       // 1, 2 or 4
};
// The DPCD MAX_LINK_RATE / LINK_BW_SET code of a rate (rate / 27000): 0x06, 0x0A, 0x14; and back.
constexpr uint8_t dp_link_bw_code(uint32_t rate_khz) { return static_cast<uint8_t>(rate_khz / 27000); }
constexpr uint32_t dp_link_rate_khz(uint8_t code) { return uint32_t{code} * 27000; }
// 12.8: bpp = 3 x bpc (24 when bpc is 0); for each rate (1.62, 2.70, 5.40 Gb/s up to the sink's maximum; only 2.70 behind a NUTMEG; 5.40
// only with a DP 1.2 source path) and each lane count (1, 2, 4 up to the sink's maximum), the first with lanes x rate x 8 / bpp >= the pixel
// clock. NoLinkConfig when none carries it.
[[nodiscard]] AtomError dp_link_config(uint32_t pixel_clock_khz, uint8_t bpc, uint32_t sink_max_rate_khz, uint8_t sink_max_lanes, bool nutmeg,
                                       bool source_hbr2, AtomDpLinkConfig* out);

// DPEncoderService (command 79) ATOM_DP_ACTION_GET_SINK_TYPE: ucLinkClock = link rate / 10, ucConfig = the DDC line id; the sink connector
// type comes back in ucStatus.
[[nodiscard]] AtomError dp_sink_type(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t ddc_line, uint32_t link_rate_khz,
                                     uint8_t* sink_type, AtomRun* run = nullptr);

enum class AtomDpBridge : uint8_t { None, Nutmeg, Travis };
// Internal DP2 for a bridge or an eDP panel with EDP_CONFIGURATION_CAP bit 0, internal DP1 for NUTMEG and TRAVIS otherwise, external DP for
// everything else.
uint8_t dp_panel_mode(AtomDpBridge bridge, bool edp, uint8_t edp_configuration_cap);
// The encoder's ATOM_ENCODER_CMD_SETUP_PANEL_MODE with the mode; internal DP2 also writes EDP_CONFIGURATION_SET = 1.
[[nodiscard]] AtomError dp_setup_panel_mode(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigEncoderArgs& encoder,
                                            uint8_t panel_mode, IAtomDpcd& dpcd);
// DPCD SET_POWER = D0 or D3, only for sinks of DPCD revision 1.1 or later (`dpcd_revision` = DPCD 0x000).
[[nodiscard]] AtomError dp_sink_power(IAtomDpcd& dpcd, uint8_t dpcd_revision, bool on);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Training

class IAtomDpTrainingHw {
 public:
  // ATOM_ENCODER_CMD_DP_LINK_TRAINING_START / _PATTERN1 / _PATTERN2 / _PATTERN3 / _COMPLETE.
  [[nodiscard]] virtual AtomError encoder_command(uint8_t action) = 0;
  // Transmitter ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH with the lane-set byte (the same for every lane).
  [[nodiscard]] virtual AtomError set_vs_emph(uint8_t lane_set) = 0;

 protected:
  IAtomDpTrainingHw() = default;
  ~IAtomDpTrainingHw() = default;
};

// The training hardware of a DIG output: DIGxEncoderControl with `encoder` and TransmitterControl with `transmitter` (lane select 0).
class AtomDigTrainingHw final : public IAtomDpTrainingHw {
 public:
  AtomDigTrainingHw(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigEncoderArgs& encoder, const AtomTransmitterArgs& transmitter)
      : interpreter_(interpreter), image_(image), encoder_(encoder), transmitter_(transmitter) {}
  [[nodiscard]] AtomError encoder_command(uint8_t action) override;
  [[nodiscard]] AtomError set_vs_emph(uint8_t lane_set) override;

 private:
  AmdAtomInterpreter& interpreter_;
  const AmdAtomImage& image_;
  AtomDigEncoderArgs encoder_;
  AtomTransmitterArgs transmitter_;
};

inline constexpr uint32_t kDpSameVoltageTries = 5;        // clock recovery: the same voltage swing tried this often fails
inline constexpr uint32_t kDpEqualizationAdjustments = 6; // channel equalization gives up after this many adjustments
inline constexpr uint32_t kDpMaxClockRecoveryLoops = 32;  // this unit's bound on a sink that keeps changing its request
inline constexpr uint32_t kDpTrainingSettleUs = 400;

struct AtomDpTrainingResult {
  uint8_t lane_set = 0;             // the voltage swing / pre-emphasis byte the link trained at
  uint32_t clock_recovery_loops = 0, equalization_loops = 0;
  bool clock_recovered = false, equalized = false;
  uint8_t pattern = 0;              // the equalization pattern: 2 or 3
};
// Steps 1-5 of 12.8 (VIDEO_ON, step 6, is the enable sequence's): reads the receiver capabilities, powers the sink (DPCD 1.1+), sets
// downspread, lane count (enhanced framing when supported) and rate, TRAINING_START, clock recovery, channel equalization; then, whether
// training succeeded or not, waits 400 us, disables the sink's pattern and sends TRAINING_COMPLETE. LinkTrainingFailed when clock recovery
// or equalization fails; a DPCD or table error is returned as it is.
[[nodiscard]] AtomError dp_link_train(IAtomDpcd& dpcd, IAtomDpTrainingHw& hw, driver::ITimeSource& time, const AtomDpLinkConfig& link,
                                      AtomDpTrainingResult* result);
// The lane-set byte for a link status (DPCD 0x202-0x207): the highest requested swing and pre-emphasis across the lanes, with the
// max-reached flags at level 3.
uint8_t dp_adjusted_lane_set(ConstByteView link_status, uint8_t lanes);

}  // namespace hardware::amd_atom
