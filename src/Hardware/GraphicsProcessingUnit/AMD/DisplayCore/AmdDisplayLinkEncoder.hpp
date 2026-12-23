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

// The DIO link encoder of DCN 1.0 to 3.2 (the DIG back end and its DP PHY layer, docs/Hardware/AMD/DisplayCore.md 12.8): the back
// end's mode, HPD line and front-end mask, its enable and the read-back of a display lit by the firmware; the DP training patterns and
// compliance patterns; the panel mode, lane count and scrambler; MST time slots; the TMDS clock pattern; PSR support; FEC.
//
// The PHY itself (INIT, ENABLE with the PHY clock and lanes, DISABLE, the voltage swing and pre-emphasis) goes through the VBIOS
// transmitter control table or the DMUB VBIOS command, which are not this unit's: IAmdDisplayTransmitter is how the caller (the
// family unit, over the AtomBios unit) supplies them. AmdDisplayDpSource joins both into the IDpSource of the existing 8b/10b link
// trainer (DpLinkTrain.hpp). No state is kept; each DIG must have one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// DIG_MODE codes (12.8): the VBIOS encoder modes. 4 and 6/7 are not used by the document.
enum class AmdDisplayDigMode : uint8_t { DpSst = 0, Lvds = 1, TmdsDvi = 2, TmdsHdmi = 3, DpMst = 5 };
// Decode a DIG_MODE value read back with the same codes as the write (12.8: never the reference's contradictory read-back helper).
// False for a code the document does not define.
[[nodiscard]] bool amd_display_decode_dig_mode(uint32_t code, AmdDisplayDigMode* mode);

// DP_DPHY_TRAINING_PATTERN_SEL values (TPS1..TPS4).
enum class AmdDisplayTrainingPattern : uint8_t { Tps1 = 0, Tps2 = 1, Tps3 = 2, Tps4 = 3 };
// The 8b/10b compliance patterns of 12.8.
enum class AmdDisplayCompliancePattern : uint8_t { D10_2, Prbs7, Prbs23 };
// DP_DPHY_INTERNAL_CTRL panel modes: 0 a normal sink, 0x1 eDP, 0x11 the special panels.
enum class AmdDisplayDpPanelMode : uint8_t { Default, Edp, Special };

// One MST stream in the time-slot allocation table: the stream encoder feeding it and its slot count (DP_MSE_SAT_SRC<k> /
// DP_MSE_SAT_SLOT_COUNT<k>). Up to four streams, at most 63 slots together (slot 0 is the MTP header).
struct AmdDisplayMstSlots {
  uint8_t stream_encoder = 0;
  uint8_t slots = 0;
};
inline constexpr uint32_t kAmdDisplayMaxMstStreams = 4;
inline constexpr uint32_t kAmdDisplayMstSlotsPerMtp = 63;

// What the VBIOS transmitter control (or the DMUB VBIOS command on DCN 3.1+) does for one PHY. The caller implements it over the
// AtomBios unit; the link encoder only names the action. Every call returns false when the table or the firmware refused.
class IAmdDisplayTransmitter {
 public:
  // SET_VOLTAGE_AND_PREEMPHASIS: one DP_TRAINING_LANEx_SET value per lane (voltage swing [1:0], pre-emphasis [4:3]; post-cursor 2 only
  // at HBR2, in `post_cursor2`, one byte per lane or empty).
  virtual bool set_voltage_and_preemphasis(ConstByteView lane_set, ConstByteView post_cursor2) = 0;

 protected:
  IAmdDisplayTransmitter() = default;
  ~IAmdDisplayTransmitter() = default;
};

class AmdDisplayLinkEncoder {
 public:
  AmdDisplayLinkEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), group_(amd_dcn_group(version)) {}

  // Whether this version has the DIO link encoder of 12.8 (DCN 1.0 to 3.2; DCN 3.5 and later moved the back end into
  // DIG_BE_CLK_CNTL, whose programming the document does not give).
  [[nodiscard]] bool supported() const;

  // DIG_BE_CNTL {DIG_MODE, DIG_HPD_SELECT = `hpd`, DIG_FE_SOURCE_SELECT = `front_ends` (bit k = stream encoder k)}.
  [[nodiscard]] AmdDisplayStatus set_back_end(uint32_t dig, AmdDisplayDigMode mode, uint32_t hpd, uint32_t front_ends);
  // DIG_BE_EN_CNTL.DIG_ENABLE.
  [[nodiscard]] AmdDisplayStatus set_enabled(uint32_t dig, bool enabled);
  // Adopt a display lit by the firmware: whether the back end is enabled and its mode (BadArgument for an undefined mode code).
  [[nodiscard]] AmdDisplayStatus read_back(uint32_t dig, bool* enabled, AmdDisplayDigMode* mode);

  // 12.8 training pattern, in the documented order: the whole DP_DPHY_TRAINING_PATTERN_SEL register = pattern,
  // DP_LINK_TRAINING_COMPLETE = 0, DPHY_BYPASS = 0, DPHY_PRBS_EN = 0.
  [[nodiscard]] AmdDisplayStatus set_training_pattern(uint32_t dp, AmdDisplayTrainingPattern pattern);
  // After training: DP_LINK_TRAINING_COMPLETE = 1.
  [[nodiscard]] AmdDisplayStatus complete_training(uint32_t dp);
  // Compliance patterns: bypass off; D10.2 = symbol 0x2AA in DP_DPHY_SYM0..2 with DPHY_ATEST_SEL_LANE0..3 = 1; PRBS7/PRBS23 =
  // DPHY_PRBS_SEL 0/1 with DPHY_PRBS_EN = 1 and the lanes' ATEST select 0; then DPHY_BYPASS = 1.
  [[nodiscard]] AmdDisplayStatus set_compliance_pattern(uint32_t dp, AmdDisplayCompliancePattern pattern);
  // Back from a compliance pattern to normal symbols: bypass, PRBS and the lanes' ATEST select off.
  [[nodiscard]] AmdDisplayStatus clear_compliance_pattern(uint32_t dp);

  // DP_DPHY_INTERNAL_CTRL = 0x1 eDP, 0x11 special panels, 0 otherwise; DP_CONFIG.DP_UDI_LANES = lanes - 1 (1, 2 or 4 lanes);
  // DP_DPHY_SCRAM_CNTL.DPHY_SCRAMBLER_ADVANCE = 1.
  [[nodiscard]] AmdDisplayStatus configure_dp(uint32_t dp, AmdDisplayDpPanelMode panel, uint32_t lanes);

  // MST time slots (up to four streams): DP_MSE_SAT0/1/2, then DP_MSE_SAT_UPDATE = 1 and every 10 us (at most 50 times) until
  // DP_MSE_SAT_UPDATE = 0 and DP_MSE_16_MTP_KEEPOUT = 0. Entries past the given ones are cleared.
  [[nodiscard]] AmdDisplayStatus set_mst_slots(uint32_t dp, ArrayView<const AmdDisplayMstSlots> streams);

  // The TMDS clock lane pattern workaround: DIG_CLOCK_PATTERN = 0x1F.
  [[nodiscard]] AmdDisplayStatus set_tmds_clock_pattern(uint32_t dig);

  // PSR support: DP_DPHY_FAST_TRAINING.DPHY_RX_FAST_TRAINING_CAPABLE, DP_DPHY_BS_SR_SWAP_CNTL.DPHY_LOAD_BS_COUNT = 5, and the GSP0 line
  // number and priority in DP_SEC_CNTL1.
  [[nodiscard]] AmdDisplayStatus set_psr_support(uint32_t dp, bool sink_fast_training, uint32_t gsp0_line, bool gsp0_priority);

  // FEC (DCN 2.0+; DP 1.4, required with DSC). Before training, with a sink that supports it: DPCD 0x120 = 1, then
  // DPHY_FEC_READY_SHADOW = 1 (Failed when the DPCD write fails; nothing is changed in the source then).
  [[nodiscard]] AmdDisplayStatus fec_prepare(uint32_t dp, IDpcdAux& aux);
  // After training: wait 7 us (1000 symbols at 1-lane RBR take 6.2 us), DPHY_FEC_EN = 1.
  [[nodiscard]] AmdDisplayStatus fec_enable(uint32_t dp);
  // DPHY_FEC_ACTIVE_STATUS.
  [[nodiscard]] AmdDisplayStatus fec_active(uint32_t dp, bool* active);
  // Off: DPHY_FEC_EN = 0; DPCD 0x120 = 0 when a sink is connected (`aux` not null; its failure is reported after the source is
  // cleared); DPHY_FEC_READY_SHADOW = 0.
  [[nodiscard]] AmdDisplayStatus fec_disable(uint32_t dp, IDpcdAux* aux);

  static constexpr uint32_t kDpcdFecConfiguration = 0x120;

 private:
  [[nodiscard]] AmdDisplayStatus check_dp(uint32_t dp) const;

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
};

// The source side of 8b/10b link training for DpLinkTrainer (DpLinkTrain.hpp) on a DCN DIG: the training patterns through the link
// encoder, the drive settings through the transmitter. `lanes` is the trained lane count (the drive value goes to each).
class AmdDisplayDpSource final : public IDpSource {
 public:
  AmdDisplayDpSource(AmdDisplayLinkEncoder& encoder, IAmdDisplayTransmitter& transmitter, driver::ITimeSource& time, uint32_t dp, uint32_t lanes)
      : encoder_(encoder), transmitter_(transmitter), time_(time), dp_(dp), lanes_(lanes) {}

  // Training starts with TPS1.
  bool start_training() override;
  // Pattern 1, 2, 3 (TPS1..TPS3) and 4 (TPS4); false for anything else.
  bool set_pattern(uint8_t pattern) override;
  bool complete_training() override;
  bool set_drive(uint8_t lane_set) override;
  void delay_us(uint32_t microseconds) override { time_.delay_us(microseconds); }

  // The status of the last failed step (Ok when none failed).
  AmdDisplayStatus last_status() const { return last_; }

 private:
  AmdDisplayLinkEncoder& encoder_;
  IAmdDisplayTransmitter& transmitter_;
  driver::ITimeSource& time_;
  uint32_t dp_;
  uint32_t lanes_;
  AmdDisplayStatus last_ = AmdDisplayStatus::Ok;
};

}  // namespace hardware::amd_display
