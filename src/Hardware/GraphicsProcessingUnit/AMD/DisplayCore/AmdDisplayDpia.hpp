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

// USB4 DisplayPort tunnelling, the DP IN adapters (DPIA) of DCN 3.1 and later (docs/Hardware/AMD/DisplayCore.Sequences.md section 7,
// DisplayCore.DmubInterface.md): the DMUB commands (QUERY_HPD_STATE for a DPIA, DPIA_DIG1_DPIA_CONTROL, DPIA_MST_ALLOC_SLOTS,
// DPIA_SET_CONFIG_ACCESS and DPIA_SET_CONFIG_REQUEST, DPIA_SET_TPS_NOTIFICATION, DPIA_HPD_INT_ENABLE) and the outbox1 SET_CONFIG_REPLY
// and DPIA_NOTIFICATION; the tunnelling DPCD of 7.1 and the bandwidth allocation of 7.2 (enable, granularity, estimate, request, the
// tunnelling interrupt, the per-USB4-router mode validation); and the link training of 7.3 through the DPIA (configuration, the
// non-transparent hop-by-hop training with SET_CONFIG messages, the transparent DPCD-only training, the 5 ms link-loss check and the
// abort clean-up). AmdDisplayDpiaDmub sends the commands through the DMCUB; the trainer talks to it through IAmdDisplayDpiaFirmware.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// --- DMUB commands (DmubInterface.md) ----------------------------------------------------------------------------------------------

inline constexpr uint8_t kDmubCmdDpia = 77, kDmubCmdQueryHpdState = 82, kDmubCmdDpiaHpdIntEnable = 86;
inline constexpr uint8_t kDmubDpiaDig1DpiaControl = 0, kDmubDpiaSetConfigAccess = 1, kDmubDpiaMstAllocSlots = 2;
inline constexpr uint8_t kDmubDpiaSetTpsNotification = 3, kDmubDpiaSetConfigRequest = 4;
inline constexpr uint8_t kDmubOutSetConfigReply = 3, kDmubOutDpiaNotification = 5;
inline constexpr uint32_t kDmubHeaderRetStatus = 1u << 16;   // dmub_cmd_header.ret_status: the firmware finished the command
inline constexpr uint8_t kAmdDpiaHpdSelectNone = 6;          // 7.3: HPD select 6 (none) in DPIA_DIG1_DPIA_CONTROL

// set_config_status: only an ACK counts as success.
enum class DmubSetConfigStatus : uint8_t { Pending = 0, Ack = 1, RxTimeout = 2, UnknownError = 3 };

// DMUB_CMD__QUERY_HPD_STATE with channel type DPIA and instance = the DPIA index (7.1).
[[nodiscard]] bool dmub_build_query_hpd_state(ByteView command64, uint8_t instance, DmubAuxChannel channel);
// The firmware's answer in the same slot: `connected` from result (1 = HPD high), `status` the aux_return_code_type. False when the slot
// is not that command, the firmware did not finish it (ret_status 0), or the status code is unknown.
[[nodiscard]] bool dmub_parse_query_hpd_state(ConstByteView reply64, bool* connected, DmubAuxResult* status);

// 7.3 DPIA_DIG1_DPIA_CONTROL (DCN 3.5+): enable or disable the DIG of a DPIA.
enum class AmdDpiaDigAction : uint8_t { Disable = 0, Enable = 1 };   // the VBIOS transmitter action codes (AtomBios.Constants.md)
struct AmdDpiaDigControl {
  AmdDpiaDigAction action = AmdDpiaDigAction::Enable;
  uint8_t dig = 0;                 // enc_id: the DIG engine
  bool mst = false;                // DIG mode: DP MST (5) or SST (0), the DIG_MODE codes of 12.8
  uint8_t lanes = 4;               // 1, 2 or 4
  uint8_t rate_code = 0;           // the DPCD 0x100 8b/10b rate code (6, 0x0A, 0x14, 0x1E)
  uint8_t front_ends = 0;          // digfe_sel: the stream encoders feeding the DIG (bit k = DIG front end k)
  uint8_t dpia = 0;                // dpia_id
  bool fec_ready = false;
};
// symclk_10khz = rate code x 27000 / 10, hpdsel = 6. False for a short slot, a lane count other than 1/2/4, or a rate code that is not
// one of the four 8b/10b codes.
[[nodiscard]] bool dmub_build_dpia_dig_control(ByteView command64, const AmdDpiaDigControl& control);
// 7.3 DPIA_MST_ALLOC_SLOTS with the total slot count (at most 63: slot 0 is the MTP header). False for a short slot or more slots.
[[nodiscard]] bool dmub_build_dpia_mst_alloc_slots(ByteView command64, uint8_t instance, uint8_t slots);
// The answer: Ok; NotSupported for immed_status 2 (MST not enabled in the DPIA); Failed for 3 (the slots in use differ from the earlier
// allocation; `in_use` gets them) and for a command the firmware did not finish; BadArgument for a slot that is not that command.
[[nodiscard]] AmdDisplayStatus dmub_parse_dpia_mst_alloc_slots(ConstByteView reply64, uint8_t* in_use);
// 7.3 SET_CONFIG through DPIA_SET_CONFIG_ACCESS (8-bit data) or the newer DPIA_SET_CONFIG_REQUEST (32-bit data).
[[nodiscard]] bool dmub_build_dpia_set_config_access(ByteView command64, uint8_t instance, uint8_t type, uint8_t data);
[[nodiscard]] bool dmub_build_dpia_set_config_request(ByteView command64, uint8_t instance, uint8_t type, uint32_t data);
// The immediate answer of either form: `complete` when the firmware finished it (ret_status 1) with `status` = immed_status; otherwise
// the reply comes later in outbox1. False for a slot that is not a SET_CONFIG command or an unknown status code.
[[nodiscard]] bool dmub_parse_dpia_set_config(ConstByteView reply64, bool* complete, DmubSetConfigStatus* status);
// 7.3 DPIA_SET_TPS_NOTIFICATION: the training pattern (DPCD 0x102 code) sent on the hops below the DPIA.
[[nodiscard]] bool dmub_build_dpia_tps_notification(ByteView command64, uint8_t instance, uint8_t tps);
// DMUB_CMD__DPIA_HPD_INT_ENABLE (firmware with dpia_hpd_int_enable_supported).
[[nodiscard]] bool dmub_build_dpia_hpd_int_enable(ByteView command64, bool enable);

// The DPIA outbox1 notifications.
struct DmubDpiaBwNotification {
  bool cm_bw_alloc_support = false, request_failed = false, request_succeeded = false, estimate_changed = false, capability_changed = false;
  uint8_t cm_id = 0, group_id = 0, granularity = 0, estimated = 0, allocated = 0;
};
struct DmubDpiaNotification {
  enum class Kind : uint8_t { SetConfigReply, BandwidthAllocation } kind = Kind::SetConfigReply;
  uint8_t instance = 0;
  DmubSetConfigStatus set_config = DmubSetConfigStatus::Pending;
  DmubDpiaBwNotification bandwidth;
};
// SET_CONFIG_REPLY and DPIA_NOTIFICATION (type BW_ALLOCATION). False for a short slot, another notification type, an unknown status,
// or an unknown DPIA notification type.
[[nodiscard]] bool dmub_parse_dpia_notification(ConstByteView slot64, DmubDpiaNotification* out);

// --- 7.1 discovery and 7.2 bandwidth allocation ------------------------------------------------------------------------------------

inline constexpr uint32_t kDpiaTunnelingCaps = 0xE000D, kDpiaInfo = 0xE000E, kDpiaUsb4DriverId = 0xE000F;
inline constexpr uint32_t kDpiaRouterTopologyId = 0xE001B, kDpiaRouterTopologyIdBytes = 5;   // 0xE001B..0xE001F
inline constexpr uint32_t kDpiaDriverBwCapability = 0xE0020, kDpiaTunnelInfo = 0xE0021, kDpiaBwGranularity = 0xE0022;
inline constexpr uint32_t kDpiaEstimatedBw = 0xE0023, kDpiaAllocatedBw = 0xE0024, kDpiaTunnelingStatus = 0xE0025;
inline constexpr uint32_t kDpiaMaxLinkRate = 0xE0028, kDpiaMaxLaneCount = 0xE0029, kDpiaBwAllocModeControl = 0xE0030, kDpiaRequestedBw = 0xE0031;
inline constexpr uint8_t kDpiaBwAllocEnable = 0xC0;   // 0xE0030: bit 7 enable, bit 6 unmask the IRQ
inline constexpr uint8_t kDpiaStatusRequestFailed = 1u << 0, kDpiaStatusRequestSucceeded = 1u << 1;
inline constexpr uint8_t kDpiaStatusEstimateChanged = 1u << 2, kDpiaStatusCapabilityChanged = 1u << 3;

struct AmdDpiaTunnelCaps {
  bool tunneling = false, panel_replay_optimization = false, bw_allocation = false;   // 0xE000D bits 0, 6, 7
  uint8_t dpia_number = 0;                 // 0xE000E [5:0]
  uint8_t cm_id = 0;                       // 0xE000F [3:0]: the USB4 connection manager (host router)
  uint8_t topology_id[kDpiaRouterTopologyIdBytes] = {};
  bool cm_bw_allocation = false;           // 0xE0020 bit 7
  uint8_t group_id = 0;                    // 0xE0021 [2:0]
};
// Read 0xE000D..0xE000F, the topology id and 0xE0020..0xE0021. Failed when an AUX read failed.
[[nodiscard]] AmdDisplayStatus amd_dpia_read_tunnel_caps(IDpcdAux& aux, AmdDpiaTunnelCaps* caps);
// The granularity divisor of 0xE0022 [1:0]: 0 -> 4 (0.25 Gb/s), 1 -> 2, 2 -> 1; 0 for the reserved value 3.
[[nodiscard]] uint32_t amd_dpia_granularity_divisor(uint8_t raw);

// The bandwidth allocation of one DPIA.
class AmdDisplayDpiaBandwidth {
 public:
  explicit AmdDisplayDpiaBandwidth(IDpcdAux& aux) : aux_(aux) {}

  // 7.2 step 1: when both the DPIA and the connection manager support it, 0xE0030 = 0xC0, then the granularity, the estimate and the
  // non-reduced rate and lane count. NotSupported (nothing written) when one side lacks it; Failed for an AUX failure or the reserved
  // granularity (allocation stays off).
  [[nodiscard]] AmdDisplayStatus enable(const AmdDpiaTunnelCaps& caps);
  // Step 2: request `kbps`: ceil(kbps x divisor / 10^6) units into 0xE0031, at most the estimate. `units` gets what was written.
  // NotSupported before enable(), Failed for an AUX failure.
  [[nodiscard]] AmdDisplayStatus request(uint64_t kbps, uint32_t* units = nullptr);
  // Step 3: the tunnelling IRQ: read 0xE0025; request failed -> request the estimate; capability changed -> re-read the granularity;
  // estimate changed -> re-read the estimate; request succeeded -> read the allocation (0xE0024); write the status back. NotSupported
  // before enable(), Failed for an AUX failure or a reserved granularity.
  [[nodiscard]] AmdDisplayStatus handle_irq(uint8_t* status = nullptr);
  // The same events from a DMUB DPIA_NOTIFICATION (the values come with it). Failed for a reserved granularity or an AUX failure.
  [[nodiscard]] AmdDisplayStatus handle_notification(const DmubDpiaBwNotification& notification);

  [[nodiscard]] bool enabled() const { return enabled_; }
  [[nodiscard]] uint32_t divisor() const { return divisor_; }
  [[nodiscard]] uint8_t estimated_units() const { return estimated_; }
  [[nodiscard]] uint8_t allocated_units() const { return allocated_; }
  [[nodiscard]] uint8_t requested_units() const { return requested_; }
  // value x 1 Gb/s / divisor, in kb/s.
  [[nodiscard]] uint64_t estimated_kbps() const { return units_kbps(estimated_); }
  [[nodiscard]] uint64_t allocated_kbps() const { return units_kbps(allocated_); }
  // The non-reduced link capability (0xE0028 rate code, 0xE0029 [4:0] lanes) that replaces the reported one.
  [[nodiscard]] uint8_t max_link_rate_code() const { return max_rate_; }
  [[nodiscard]] uint8_t max_lanes() const { return max_lanes_; }
  [[nodiscard]] uint64_t units_kbps(uint32_t units) const { return divisor_ == 0 ? 0 : uint64_t(units) * 1'000'000 / divisor_; }

 private:
  [[nodiscard]] bool read_byte(uint32_t address, uint8_t* value) { return aux_.dpcd_read(address, ByteView(value, 1)); }
  [[nodiscard]] bool write_byte(uint32_t address, uint8_t value) { return aux_.dpcd_write(address, ConstByteView(&value, 1)); }
  [[nodiscard]] bool read_granularity();
  [[nodiscard]] AmdDisplayStatus write_request(uint32_t units);

  IDpcdAux& aux_;
  bool enabled_ = false;
  uint32_t divisor_ = 0;
  uint8_t estimated_ = 0, allocated_ = 0, requested_ = 0, max_rate_ = 0, max_lanes_ = 0;
};

// 7.2 step 4: what one DPIA needs.
struct AmdDpiaValidation {
  uint8_t cm_id = 0;               // the USB4 host router
  uint64_t required_kbps = 0;      // the stream bandwidth of the DPIA's link
  bool mst_8b10b = false;          // an 8b/10b MST link: plus one MTP slot (a 64th of the link bandwidth, rounded up)
  uint64_t link_kbps = 0;          // the link's usable bandwidth (amd_display_dp_link_bandwidth_kbps)
  uint32_t divisor = 0;            // the DPIA's granularity divisor
  uint64_t estimated_kbps = 0, allocated_kbps = 0;
};
inline constexpr uint32_t kAmdDpiaMaxRouters = 8;
// Each DPIA's need rounded up to its granularity, summed per router; a router passes when the total does not exceed its estimate (the
// largest of its DPIAs; one DPIA or nothing allocated) or its allocations plus the largest remaining estimate. True for no DPIA; false
// for a zero divisor or more routers than kAmdDpiaMaxRouters.
[[nodiscard]] bool amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation> dpias);

// --- 7.3 SET_CONFIG and training ---------------------------------------------------------------------------------------------------

// SET_CONFIG message types and SET_TRAINING stages.
inline constexpr uint8_t kDpiaSetConfigSetLink = 0x01, kDpiaSetConfigSetPhyTestMode = 0x05, kDpiaSetConfigSetTraining = 0x18;
inline constexpr uint8_t kDpiaSetConfigSetVspe = 0x19;
inline constexpr uint8_t kDpiaStageDprxDone = 0x00, kDpiaStageTps1 = 0x01, kDpiaStageTps2 = 0x02, kDpiaStageTps3 = 0x03;
inline constexpr uint8_t kDpiaStageTps4 = 0x07, kDpiaStageUfpDone = 0xFF;
inline constexpr uint8_t kDpiaSetLinkNonTransparent = 0x01;
// SET_VSPE data from a DP_TRAINING_LANEx_SET value: [1:0] swing, bit 2 max swing reached, [4:3] pre-emphasis, bit 5 max pre-emphasis.
[[nodiscard]] constexpr uint8_t amd_dpia_vspe(uint8_t lane_set) { return uint8_t(lane_set & 0x3F); }

// What the training needs from the firmware.
class IAmdDisplayDpiaFirmware {
 public:
  // SET_CONFIG `type`/`data` for DPIA `instance`, waiting for the reply. False when the command did not reach the firmware or no reply
  // came; `status` is what the firmware answered (only Ack is success).
  virtual bool set_config(uint8_t instance, uint8_t type, uint8_t data, DmubSetConfigStatus* status) = 0;
  // DPIA_SET_TPS_NOTIFICATION. False when the command did not reach the firmware.
  virtual bool tps_notification(uint8_t instance, uint8_t tps) = 0;

 protected:
  IAmdDisplayDpiaFirmware() = default;
  ~IAmdDisplayDpiaFirmware() = default;
};

// Where the DMUB transport hands the outbox1 notifications it read while waiting for a SET_CONFIG reply but does not own (AUX replies,
// HPD, bandwidth allocation, replies for other DPIAs).
class IAmdDisplayDmubOutboxSink {
 public:
  virtual void deliver(ConstByteView slot64) = 0;

 protected:
  IAmdDisplayDmubOutboxSink() = default;
  ~IAmdDisplayDmubOutboxSink() = default;
};

// The DPIA commands through the DMCUB.
struct AmdDisplayDpiaDmubOptions {
  bool set_config_request = false;     // use DPIA_SET_CONFIG_REQUEST instead of DPIA_SET_CONFIG_ACCESS
  uint64_t reply_timeout_us = 100'000; // how long to poll outbox1 for a SET_CONFIG_REPLY
  uint64_t poll_us = 100;
};
class AmdDisplayDpiaDmub final : public IAmdDisplayDpiaFirmware {
 public:
  AmdDisplayDpiaDmub(AmdDisplayDmub& dmub, driver::ITimeSource& time, IAmdDisplayDmubOutboxSink& sink, const AmdDisplayDpiaDmubOptions& options = {})
      : dmub_(dmub), time_(time), sink_(sink), options_(options) {}

  // The SET_CONFIG command with reply; an unfinished command waits for the outbox1 SET_CONFIG_REPLY of the same instance (other
  // notifications go to the sink). False when the command failed to run or no reply came within the timeout.
  bool set_config(uint8_t instance, uint8_t type, uint8_t data, DmubSetConfigStatus* status) override;
  bool tps_notification(uint8_t instance, uint8_t tps) override;
  // QUERY_HPD_STATE for DPIA `instance`. Failed when the firmware did not run or finish it, or answered with an AUX error.
  [[nodiscard]] AmdDisplayStatus query_hpd(uint8_t instance, bool* connected);
  // DPIA_DIG1_DPIA_CONTROL. BadArgument for what dmub_build_dpia_dig_control refuses; Failed when the firmware did not take it.
  [[nodiscard]] AmdDisplayStatus dig_control(const AmdDpiaDigControl& control);
  // DPIA_MST_ALLOC_SLOTS with dmub_parse_dpia_mst_alloc_slots's answer.
  [[nodiscard]] AmdDisplayStatus mst_alloc_slots(uint8_t instance, uint8_t slots, uint8_t* in_use);
  [[nodiscard]] AmdDisplayStatus hpd_int_enable(bool enable);

 private:
  [[nodiscard]] bool wait_reply(uint8_t instance, DmubSetConfigStatus* status);

  AmdDisplayDmub& dmub_;
  driver::ITimeSource& time_;
  IAmdDisplayDmubOutboxSink& sink_;
  AmdDisplayDpiaDmubOptions options_;
};

// 7.1: the DPCD of a DPIA through DMUB DP_AUX_ACCESS (channel DPIA, instance = the DPIA) and the outbox1 DP_AUX_REPLY, with the retry
// policy of DisplayCore.md 12.14 and the 4 ms DPIA defer wait: native reads and writes in 16-byte transactions; AUX DEFER retried at
// least 7 times and until 50 ms of defers; invalid replies twice (400 us apart); timeouts (the firmware's or no reply in time) three
// times; NACK, a gone sink or a firmware error fail at once.
class AmdDisplayDpiaAux final : public IDpcdAux {
 public:
  AmdDisplayDpiaAux(AmdDisplayDmub& dmub, driver::ITimeSource& time, IAmdDisplayDmubOutboxSink& sink, uint8_t dpia,
                    uint64_t reply_timeout_us = 100'000)
      : dmub_(dmub), time_(time), sink_(sink), dpia_(dpia), reply_timeout_us_(reply_timeout_us) {}

  bool dpcd_read(uint32_t address, ByteView out) override { return native(false, address, out, ConstByteView()) == AmdDisplayStatus::Ok; }
  bool dpcd_write(uint32_t address, ConstByteView data) override { return native(true, address, ByteView(), data) == AmdDisplayStatus::Ok; }
  // BadArgument for an address range beyond 20 bits; Failed for NACK, a gone sink, a firmware error or a failed command; Timeout when
  // the retries ran out.
  [[nodiscard]] AmdDisplayStatus native(bool write, uint32_t address, ByteView read, ConstByteView data);

  static constexpr uint64_t kDeferWaitUs = 4000, kDeferBudgetUs = 50'000, kInvalidWaitUs = 400, kPollUs = 10;
  static constexpr uint32_t kMinDefers = 7, kInvalidRetries = 2, kTimeoutRetries = 3, kHardAttemptLimit = 256;

 private:
  [[nodiscard]] AmdDisplayStatus transact(const DmubAuxAccess& access, DmubNotification* reply, bool* replied);
  [[nodiscard]] AmdDisplayStatus with_retries(const DmubAuxAccess& access, DmubNotification* reply);

  AmdDisplayDmub& dmub_;
  driver::ITimeSource& time_;
  IAmdDisplayDmubOutboxSink& sink_;
  uint8_t dpia_;
  uint64_t reply_timeout_us_;
};

enum class AmdDpiaLttprMode : uint8_t { None, Transparent, NonTransparent };
struct AmdDpiaTrainingOptions {
  uint8_t instance = 0;            // the DPIA (DMUB instance of its SET_CONFIG messages)
  AmdDpiaLttprMode mode = AmdDpiaLttprMode::NonTransparent;
  uint32_t repeaters = 0;          // PHY_REPEATER_CNT decoded; the DPIA itself is one of them (the first hop), so non-transparent needs >= 1
  bool fec_ready = true;           // DPCD 0x120 FEC_READY (8b/10b)
  bool downspread = true;          // DPCD 0x107 (with the link settings), when the sink has it
  bool consolidated_training = false;   // DMUB trains the link itself: no SET_LINK 0 on abort
};
struct AmdDpiaTrainingOutcome {
  AmdDisplayDpTrainingResult result = AmdDisplayDpTrainingResult::Abort;
  bool link_lost = false;          // trained, but the 5 ms check found the link down (reported as EqFailEq)
  uint32_t failed_hop = 0;         // the hop being trained when it ended (repeaters numbered from the sink side, the DPIA the highest)
  uint32_t hops_trained = 0;
  uint32_t cr_tries = 0, eq_tries = 0;
  uint8_t eq_pattern = 0;          // the sink's EQ pattern (DPCD code)
  uint8_t lane_set[4] = {};        // the sink's final lane settings
  DmubSetConfigStatus last_set_config = DmubSetConfigStatus::Pending;
};

class AmdDisplayDpiaTrainer {
 public:
  AmdDisplayDpiaTrainer(IDpcdAux& aux, IAmdDisplayDpiaFirmware& firmware, driver::ITimeSource& time) : aux_(aux), firmware_(firmware), time_(time) {}

  // 7.3 steps 1 to 4 for an 8b/10b setting. BadArgument (nothing done) for a setting that is not a valid 8b/10b one, more than eight
  // repeaters, or non-transparent mode without a repeater (the DPIA counts as one). Otherwise Ok with the result in `outcome`; a failed
  // AUX transfer or a SET_CONFIG that was not acknowledged is Abort (with the clean-up of step 4).
  [[nodiscard]] AmdDisplayStatus train(const AmdDisplayDpLinkSetting& setting, const AmdDpiaTrainingOptions& options, AmdDpiaTrainingOutcome* outcome);

  static constexpr uint32_t kCrMaxTries = 100, kCrSameSwingLimit = 5, kEqMaxTries = 6;
  static constexpr uint32_t kCrWaitUs = 100;               // non-transparent CR status wait
  static constexpr uint32_t kClockSyncUs = 16'000;         // the second sink EQ iteration waits at least this long
  static constexpr uint32_t kLinkCheckDelayUs = 5'000;
  static constexpr uint32_t kFecConfiguration = 0x120;
  static constexpr uint32_t kChannelCodingSet = 0x108;

 private:
  struct Hop;
  struct Status {
    uint8_t lane[2];
    uint8_t align;
    uint8_t adjust[2];
  };
  [[nodiscard]] bool read_status(uint32_t hop, Status* status);
  [[nodiscard]] bool send(uint8_t type, uint8_t data, AmdDpiaTrainingOutcome* outcome);
  [[nodiscard]] bool write_pattern(const Hop& hop, uint8_t pattern);
  [[nodiscard]] bool write_lanes(const Hop& hop, const uint8_t* lane_set);
  [[nodiscard]] AmdDisplayDpTrainingResult clock_recovery(const Hop& hop, uint8_t* lane_set, AmdDpiaTrainingOutcome* outcome);
  [[nodiscard]] AmdDisplayDpTrainingResult equalisation(const Hop& hop, uint8_t* lane_set, AmdDpiaTrainingOutcome* outcome);
  [[nodiscard]] AmdDisplayDpTrainingResult end_hop(const Hop& hop, AmdDisplayDpTrainingResult result, AmdDpiaTrainingOutcome* outcome);
  void abort_hop(uint32_t hop, bool consolidated, AmdDpiaTrainingOutcome* outcome);

  IDpcdAux& aux_;
  IAmdDisplayDpiaFirmware& firmware_;
  driver::ITimeSource& time_;
  uint8_t instance_ = 0;
  bool non_transparent_ = false;
  uint32_t repeaters_ = 0;
};

}  // namespace hardware::amd_display
