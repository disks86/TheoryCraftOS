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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"

namespace hardware::amd_atom {

namespace {

constexpr uint8_t kAuxReplyAck = 0x0, kAuxReplyDefer = 0x2;   // native reply codes in bits 7:4 of the reply status (bits 1:0 after the shift)

uint8_t lane_nibble(ConstByteView bytes, uint32_t first, uint8_t lane) {
  uint8_t byte = 0;
  if (!bytes.try_get(first + lane / 2u, &byte)) [[unlikely]] return 0;
  return static_cast<uint8_t>((byte >> (4 * (lane & 1u))) & 0xF);
}

bool clock_recovered(ConstByteView status, uint8_t lanes) {
  bool ok = true;
  for (uint8_t lane = 0; lane < lanes; ++lane) ok &= (lane_nibble(status, 0, lane) & dpcd::kLaneCrDone) != 0;
  return ok;
}

bool equalized(ConstByteView status, uint8_t lanes) {
  constexpr uint8_t kAll = dpcd::kLaneCrDone | dpcd::kLaneChannelEqDone | dpcd::kLaneSymbolLocked;
  uint8_t align = 0;
  if (!status.try_get(2, &align)) [[unlikely]] return false;
  bool ok = (align & dpcd::kInterlaneAlignDone) != 0;
  for (uint8_t lane = 0; lane < lanes; ++lane) ok &= (lane_nibble(status, 0, lane) & kAll) == kAll;
  return ok;
}

// The DP 1.1/1.2 wait before reading the link status: TRAINING_AUX_RD_INTERVAL x 4 ms, or 100 us (clock recovery) / 400 us (equalization)
// when it is 0.
uint64_t status_delay_us(uint8_t interval, bool equalization) {
  const uint8_t value = interval & 0x7F;
  if (value == 0) return equalization ? 400 : 100;
  return uint64_t{value} * 4000;
}

AtomError write_byte(IAtomDpcd& dpcd, uint32_t address, uint8_t value) {
  const uint8_t data[1] = {value};
  return dpcd.write(address, ConstByteView(data, 1));
}

// The lane set for every lane on the source (transmitter) and the sink (TRAINING_LANEx_SET).
AtomError set_lanes(IAtomDpcd& dpcd, IAtomDpTrainingHw& hw, uint8_t lane_set, uint8_t lanes) {
  if (const AtomError e = hw.set_vs_emph(lane_set); e != AtomError::None) [[unlikely]] return e;
  uint8_t data[4] = {lane_set, lane_set, lane_set, lane_set};
  return dpcd.write(dpcd::kTrainingLane0Set, ConstByteView(data, lanes));
}

AtomError read_status(IAtomDpcd& dpcd, uint8_t (&status)[dpcd::kLinkStatusBytes]) {
  return dpcd.read(dpcd::kLane01Status, ByteView(status, dpcd::kLinkStatusBytes));
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------

AtomError AtomAuxDpcd::transfer(AtomAuxTransaction& t, ByteView reply_data) {
  for (uint32_t attempt = 0;; ++attempt) {
    AtomAuxReply reply;
    if (const AtomError e = aux_transaction(interpreter_, image_, t, reply_data, &reply); e != AtomError::None) [[unlikely]] return e;
    if (reply.status == AtomAuxStatus::Timeout) [[unlikely]] return AtomError::Timeout;
    if (reply.status != AtomAuxStatus::Replied) [[unlikely]] return AtomError::AuxFailed;
    const uint8_t code = reply.reply_code & 0x3;
    if (code == kAuxReplyAck) {
      if (!t.write && reply.copied != t.read_size) [[unlikely]] return AtomError::AuxFailed;
      return AtomError::None;
    }
    if (code != kAuxReplyDefer || attempt >= kDeferRetries) [[unlikely]] return AtomError::AuxFailed;
    time_.delay_us(kDeferDelayUs);
  }
}

AtomError AtomAuxDpcd::read(uint32_t address, ByteView out) {
  for (uint64_t done = 0; done < out.size();) {
    const uint64_t left = out.size() - done;
    const uint32_t piece = static_cast<uint32_t>(left < kAuxMaxPayload ? left : kAuxMaxPayload);
    AtomAuxTransaction t;
    t.address = address + static_cast<uint32_t>(done);
    t.request = kNativeRead;
    t.read_size = piece;
    t.channel_id = channel_id_;
    t.hpd_pin = hpd_pin_;
    if (const AtomError e = transfer(t, out.subview(done, piece)); e != AtomError::None) [[unlikely]] return e;
    done += piece;
  }
  return AtomError::None;
}

AtomError AtomAuxDpcd::write(uint32_t address, ConstByteView data) {
  for (uint64_t done = 0; done < data.size();) {
    const uint64_t left = data.size() - done;
    const uint32_t piece = static_cast<uint32_t>(left < kAuxMaxPayload ? left : kAuxMaxPayload);
    AtomAuxTransaction t;
    t.address = address + static_cast<uint32_t>(done);
    t.request = kNativeWrite;
    t.write = true;
    t.payload = data.subview(done, piece);
    t.channel_id = channel_id_;
    t.hpd_pin = hpd_pin_;
    if (const AtomError e = transfer(t, ByteView()); e != AtomError::None) [[unlikely]] return e;
    done += piece;
  }
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AtomError dp_link_config(uint32_t pixel_clock_khz, uint8_t bpc, uint32_t sink_max_rate_khz, uint8_t sink_max_lanes, bool nutmeg, bool source_hbr2,
                         AtomDpLinkConfig* out) {
  *out = AtomDpLinkConfig();
  const uint64_t bpp = bpc == 0 ? 24 : uint64_t{bpc} * 3;
  constexpr uint32_t kRates[3] = {162000, 270000, 540000};
  constexpr uint8_t kLanes[3] = {1, 2, 4};
  for (const uint32_t rate : kRates) {
    if (rate > sink_max_rate_khz) break;
    if (nutmeg && rate != 270000) continue;
    if (rate == 540000 && !source_hbr2) continue;
    for (const uint8_t lanes : kLanes) {
      if (lanes > sink_max_lanes) break;
      if (uint64_t{lanes} * rate * 8 / bpp >= pixel_clock_khz) {
        out->rate_khz = rate;
        out->lanes = lanes;
        return AtomError::None;
      }
    }
  }
  return AtomError::NoLinkConfig;
}

AtomError dp_sink_type(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t ddc_line, uint32_t link_rate_khz, uint8_t* sink_type,
                       AtomRun* run) {
  *sink_type = 0;
  if (!image.is_open() || !interpreter.ready()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.command_table(command::kDPEncoderService);
  if (!table.present()) [[unlikely]] return table.error;
  namespace p = legacy::DP_ENCODER_SERVICE_PARAMETERS;
  if (link_rate_khz / 10 > 0xFFFF) [[unlikely]] return AtomError::BadArgument;
  AtomParams<16> ps;   // DP_ENCODER_SERVICE_PS_ALLOCATION_V2 is 16 bytes
  ps.set(p::ucLinkClock, link_rate_khz / 10);
  ps.set(p::ucConfig, ddc_line);
  ps.set(p::ucAction, legacy::ATOM_DP_ACTION_GET_SINK_TYPE);
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;
  const AtomRun result = interpreter.execute(command::kDPEncoderService, ps.view());
  if (run) *run = result;
  if (!result.ok()) [[unlikely]] return result.error;
  *sink_type = static_cast<uint8_t>(ps.get(p::ucStatus));
  return AtomError::None;
}

uint8_t dp_panel_mode(AtomDpBridge bridge, bool edp, uint8_t edp_configuration_cap) {
  const bool internal_cap = (edp_configuration_cap & 0x1) != 0;
  if ((bridge != AtomDpBridge::None || edp) && internal_cap) return legacy::DP_PANEL_MODE_INTERNAL_DP2_MODE;
  if (bridge != AtomDpBridge::None) return legacy::DP_PANEL_MODE_INTERNAL_DP1_MODE;
  return legacy::DP_PANEL_MODE_EXTERNAL_DP_MODE;
}

AtomError dp_setup_panel_mode(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDigEncoderArgs& encoder, uint8_t panel_mode,
                              IAtomDpcd& dpcd) {
  AtomDigEncoderArgs a = encoder;
  a.action = legacy::ATOM_ENCODER_CMD_SETUP_PANEL_MODE;
  a.panel_mode = panel_mode;
  if (const AtomError e = dig_encoder_control(interpreter, image, a); e != AtomError::None) [[unlikely]] return e;
  if (panel_mode == legacy::DP_PANEL_MODE_INTERNAL_DP2_MODE) return write_byte(dpcd, dpcd::kEdpConfigurationSet, 1);
  return AtomError::None;
}

AtomError dp_sink_power(IAtomDpcd& dpcd, uint8_t dpcd_revision, bool on) {
  if (dpcd_revision < 0x11) return AtomError::None;   // DPCD 1.0 has no SET_POWER
  return write_byte(dpcd, dpcd::kSetPower, on ? dpcd::kPowerD0 : dpcd::kPowerD3);
}

AtomError AtomDigTrainingHw::encoder_command(uint8_t action) {
  AtomDigEncoderArgs a = encoder_;
  a.action = action;
  return dig_encoder_control(interpreter_, image_, a);
}

AtomError AtomDigTrainingHw::set_vs_emph(uint8_t lane_set) {
  AtomTransmitterArgs a = transmitter_;
  a.action = legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH;
  a.lane_select = 0;
  a.lane_set = lane_set;
  return transmitter_control(interpreter_, image_, a);
}

uint8_t dp_adjusted_lane_set(ConstByteView link_status, uint8_t lanes) {
  uint8_t swing = 0, emphasis = 0;
  for (uint8_t lane = 0; lane < lanes; ++lane) {
    const uint8_t request = lane_nibble(link_status, 4, lane);
    const uint8_t v = request & 0x3, p = (request >> 2) & 0x3;
    swing = v > swing ? v : swing;
    emphasis = p > emphasis ? p : emphasis;
  }
  uint8_t set = static_cast<uint8_t>(swing | (emphasis << dpcd::kPreEmphasisShift));
  set |= swing >= 3 ? dpcd::kMaxSwingReached : 0;
  set |= emphasis >= 3 ? dpcd::kMaxPreEmphasisReached : 0;
  return set;
}

AtomError dp_link_train(IAtomDpcd& dpcd, IAtomDpTrainingHw& hw, driver::ITimeSource& time, const AtomDpLinkConfig& link, AtomDpTrainingResult* result) {
  *result = AtomDpTrainingResult();
  const uint8_t lanes = link.lanes;
  if ((lanes != 1 && lanes != 2 && lanes != 4) || link.rate_khz == 0 || link.rate_khz % 27000 != 0 || link.rate_khz / 27000 > 0xFF) [[unlikely]] {
    return AtomError::BadArgument;
  }
  uint8_t caps[dpcd::kCapsBytes] = {};
  if (const AtomError e = dpcd.read(dpcd::kRevision, ByteView(caps, dpcd::kCapsBytes)); e != AtomError::None) [[unlikely]] return e;
  const uint8_t revision = caps[dpcd::kRevision];
  const uint8_t max_lanes = caps[dpcd::kMaxLaneCount];
  const uint8_t interval = caps[dpcd::kTrainingAuxReadInterval];

  // Step 1.
  if (const AtomError e = dp_sink_power(dpcd, revision, true); e != AtomError::None) [[unlikely]] return e;
  const uint8_t spread = (caps[dpcd::kMaxDownspread] & 0x1) ? dpcd::kSpreadAmp0_5 : 0;
  if (const AtomError e = write_byte(dpcd, dpcd::kDownspreadCtrl, spread); e != AtomError::None) [[unlikely]] return e;
  const uint8_t lane_count = static_cast<uint8_t>(lanes | ((max_lanes & dpcd::kEnhancedFraming) ? dpcd::kEnhancedFraming : 0));
  if (const AtomError e = write_byte(dpcd, dpcd::kLaneCountSet, lane_count); e != AtomError::None) [[unlikely]] return e;
  if (const AtomError e = write_byte(dpcd, dpcd::kLinkBwSet, dp_link_bw_code(link.rate_khz)); e != AtomError::None) [[unlikely]] return e;
  // Step 2.
  if (const AtomError e = hw.encoder_command(legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_START); e != AtomError::None) [[unlikely]] return e;
  if (const AtomError e = write_byte(dpcd, dpcd::kTrainingPatternSet, 0); e != AtomError::None) [[unlikely]] return e;

  AtomError outcome = AtomError::None;
  uint8_t status[dpcd::kLinkStatusBytes] = {};
  uint8_t lane_set = 0;
  // Step 3: clock recovery.
  do {
    if ((outcome = hw.encoder_command(legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN1)) != AtomError::None) [[unlikely]] break;
    if ((outcome = write_byte(dpcd, dpcd::kTrainingPatternSet, 1)) != AtomError::None) [[unlikely]] break;
    if ((outcome = set_lanes(dpcd, hw, lane_set, lanes)) != AtomError::None) [[unlikely]] break;
    time.delay_us(kDpTrainingSettleUs);
    uint8_t voltage = 0xFF;
    uint32_t same_voltage = 0;
    for (;;) {
      time.delay_us(status_delay_us(interval, false));
      if ((outcome = read_status(dpcd, status)) != AtomError::None) [[unlikely]] break;
      ++result->clock_recovery_loops;
      if (clock_recovered(ConstByteView(status, dpcd::kLinkStatusBytes), lanes)) {
        result->clock_recovered = true;
        break;
      }
      if ((lane_set & dpcd::kMaxSwingReached) != 0 || result->clock_recovery_loops >= kDpMaxClockRecoveryLoops) [[unlikely]] {
        outcome = AtomError::LinkTrainingFailed;
        break;
      }
      if ((lane_set & dpcd::kSwingMask) == voltage) {
        if (++same_voltage >= kDpSameVoltageTries) [[unlikely]] {
          outcome = AtomError::LinkTrainingFailed;
          break;
        }
      } else {
        same_voltage = 0;
      }
      voltage = lane_set & dpcd::kSwingMask;
      lane_set = dp_adjusted_lane_set(ConstByteView(status, dpcd::kLinkStatusBytes), lanes);
      if ((outcome = set_lanes(dpcd, hw, lane_set, lanes)) != AtomError::None) [[unlikely]] break;
    }
  } while (false);

  // Step 4: channel equalization.
  if (outcome == AtomError::None) {
    const bool tps3 = (max_lanes & dpcd::kTps3Supported) != 0;
    result->pattern = tps3 ? 3 : 2;
    do {
      if ((outcome = hw.encoder_command(tps3 ? legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN3
                                             : legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN2)) != AtomError::None) [[unlikely]] {
        break;
      }
      if ((outcome = write_byte(dpcd, dpcd::kTrainingPatternSet, result->pattern)) != AtomError::None) [[unlikely]] break;
      uint32_t adjustments = 0;
      for (;;) {
        time.delay_us(status_delay_us(interval, true));
        if ((outcome = read_status(dpcd, status)) != AtomError::None) [[unlikely]] break;
        ++result->equalization_loops;
        if (equalized(ConstByteView(status, dpcd::kLinkStatusBytes), lanes)) {
          result->equalized = true;
          break;
        }
        if (adjustments >= kDpEqualizationAdjustments) [[unlikely]] {
          outcome = AtomError::LinkTrainingFailed;
          break;
        }
        lane_set = dp_adjusted_lane_set(ConstByteView(status, dpcd::kLinkStatusBytes), lanes);
        if ((outcome = set_lanes(dpcd, hw, lane_set, lanes)) != AtomError::None) [[unlikely]] break;
        ++adjustments;
      }
    } while (false);
  }
  result->lane_set = lane_set;

  // Step 5, whatever the outcome: the sink leaves training and the encoder completes it.
  time.delay_us(kDpTrainingSettleUs);
  const AtomError off = write_byte(dpcd, dpcd::kTrainingPatternSet, 0);
  const AtomError complete = hw.encoder_command(legacy::ATOM_ENCODER_CMD_DP_LINK_TRAINING_COMPLETE);
  if (outcome != AtomError::None) [[unlikely]] return outcome;
  if (off != AtomError::None) [[unlikely]] return off;
  return complete;
}

}  // namespace hardware::amd_atom
