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

// DisplayPort link training beyond the 8b/10b steps (docs/Hardware/AMD/DisplayCore.md 12.12): 128b/132b (UHBR) training through the HPO
// DP link encoder (channel equalisation with TX FFE presets, interlane alignment, CDS), the fallback rules (the 8b/10b clock-recovery and
// equalisation rules, and the bandwidth-ordered fallback table used for 128b/132b links), and the retry loop of step 6 around either
// trainer. The 8b/10b steps themselves are the existing DpLinkTrainer's (through AmdDisplayDpSource).
//
// The DPCD bit positions the document names but does not give (the 128b/132b lane status and alignment bits, the TPS2_CDS pattern code,
// the UHBR codes of DPCD 0x100, the 128b/132b channel coding value) are those of the DisplayPort 2.0 specification as the reference
// driver's headers define them; the status file lists them.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// A link setting: the rate in units of 10 Mb/s per lane (RBR 162, HBR 270, HBR2 540, HBR3 810; UHBR10 1000, UHBR13.5 1350, UHBR20 2000)
// and 1, 2 or 4 lanes.
struct AmdDisplayDpLinkSetting {
  uint32_t rate_10mbps = 0;
  uint32_t lanes = 0;
  constexpr bool operator==(const AmdDisplayDpLinkSetting& o) const { return rate_10mbps == o.rate_10mbps && lanes == o.lanes; }
};
inline constexpr uint32_t kAmdDisplayRbr = 162, kAmdDisplayHbr = 270, kAmdDisplayHbr2 = 540, kAmdDisplayHbr3 = 810;

[[nodiscard]] constexpr bool amd_display_dp_is_uhbr(uint32_t rate_10mbps) { return rate_10mbps >= kAmdDisplayUhbr10; }
// Whether a setting is one of the rates and lane counts above.
[[nodiscard]] bool amd_display_dp_setting_valid(const AmdDisplayDpLinkSetting& setting);
// The usable bandwidth in kb/s: 8b/10b rate x 10000 x lanes x 8/10; 128b/132b amd_display_uhbr_bandwidth_kbps. 0 for an invalid setting.
[[nodiscard]] uint64_t amd_display_dp_link_bandwidth_kbps(const AmdDisplayDpLinkSetting& setting);
// The DPCD 0x100 code: 8b/10b the rate in 0.27 Gb/s units (6, 0x0A, 0x14, 0x1E); 128b/132b UHBR10 1, UHBR20 2, UHBR13.5 4. 0 if invalid.
[[nodiscard]] uint8_t amd_display_dp_rate_code(uint32_t rate_10mbps);

// How a training attempt ended.
enum class AmdDisplayDpTrainingResult : uint8_t {
  Success,
  CrFailLane0,       // 8b/10b clock recovery: no lane, lane 0 only, lanes 0 and 1 achieved it (the lane groups the fallback uses)
  CrFailLane1,
  CrFailLane23,
  EqFailEq,          // 8b/10b channel equalisation failed with CR kept
  EqFailCrPartial,   // ... CR lost on some lanes
  EqFailCr,          // ... CR lost on all lanes
  LtFailed,          // 128b/132b: the sink reported LT_FAILED
  MaxLoopCount,      // 128b/132b: 20 channel-EQ loops without EQ done
  EqDoneTimeout,     // 128b/132b: no interlane alignment within 400 ms of the start of EQ
  CdsTimeout,        // 128b/132b: no CDS alignment and symbol lock within (repeaters + 1) x 20 ms
  Abort,             // an AUX or PHY failure: the sink may be gone
};

// The 8b/10b fallback (12.12): a CR failure lowers the rate first (HBR3, HBR2, HBR, RBR); at RBR the lane count goes to the lanes that
// achieved CR (none: no fallback) with the rate back at the maximum. An EQ failure lowers the lane count first (4, 2, 1), then the rate
// with the maximum lane count, and the maximum rate follows it down (so a later CR fallback cannot climb back); "EQ fail CR" lowers the
// rate directly. False when there is nothing lower (and for results that allow no fallback).
[[nodiscard]] bool amd_display_dp_fallback_8b10b(AmdDisplayDpLinkSetting* max, AmdDisplayDpLinkSetting* current, AmdDisplayDpTrainingResult result);
// The fallback table of 12.12 (128b/132b links): the next entry after `current` whose lanes and rate do not exceed `max`, skipping
// UHBR13.5 when the sink does not list it. False after an abort, for a setting not in the table, or at its end.
[[nodiscard]] bool amd_display_dp_fallback_table(const AmdDisplayDpLinkSetting& max, bool uhbr13_5_supported, AmdDisplayDpLinkSetting* current,
                                                 AmdDisplayDpTrainingResult result);
// The fallback a link uses: the table when the maximum setting is a 128b/132b one, else the 8b/10b rules.
[[nodiscard]] bool amd_display_dp_fallback(AmdDisplayDpLinkSetting* max, bool uhbr13_5_supported, AmdDisplayDpLinkSetting* current,
                                           AmdDisplayDpTrainingResult result);
inline constexpr uint32_t kAmdDisplayDpFallbackEntries = 21;
[[nodiscard]] AmdDisplayDpLinkSetting amd_display_dp_fallback_entry(uint32_t index);

// --- 128b/132b training ------------------------------------------------------------------------------------------------------------

// The PHY drive of a 128b/132b link: the VBIOS transmitter call SET_VOLTAGE_AND_PREEMPHASIS with one TX FFE preset (0..15) per lane
// (Sequences 1.2), the AtomBios unit's. False when the table or the firmware refused.
class IAmdDisplayUhbrPhy {
 public:
  virtual bool set_ffe_presets(ConstByteView presets) = 0;

 protected:
  IAmdDisplayUhbrPhy() = default;
  ~IAmdDisplayUhbrPhy() = default;
};

struct AmdDisplayUhbrTrainingOptions {
  uint32_t repeaters = 0;              // LTTPRs on the link (the CDS limit grows by 20 ms per repeater)
  bool downspread = true;              // DPCD 0x107: 0.5 % at 30 kHz unless disabled
  bool enhanced_framing = true;        // DPCD 0x101 bit 7
};

class AmdDisplayUhbrTrainer {
 public:
  AmdDisplayUhbrTrainer(AmdDisplayHpoDpLinkEncoder& encoder, IAmdDisplayUhbrPhy& phy, IDpcdAux& aux, driver::ITimeSource& time)
      : encoder_(encoder), phy_(phy), aux_(aux), time_(time) {}

  // 12.12 128b/132b on HPO link encoder `link`: the link configuration (0x100 rate, 0x101 lanes, 0x107 downspread, 0x108 = 128b/132b);
  // TPS1 and 0x102 = 1; the sink's interval from 0x2216 ((value + 1) x 1 ms or 2 ms); the requested presets (the highest of the lanes,
  // applied to every lane), TPS2 and 0x102 = 2 with the presets in one AUX write; the channel-EQ loop (at most 20, LT_FAILED ends it);
  // EQ interlane alignment every 2.5 ms within 400 ms of the start of EQ; CDS (0x102 = 3) every 2.5 ms within (repeaters + 1) x 20 ms;
  // then 0x102 = 0 and the encoder in link-active mode. BadArgument (nothing done) for a setting that is not a 128b/132b one; otherwise
  // Ok with the result in `result` (an AUX, PHY or encoder failure is Abort).
  [[nodiscard]] AmdDisplayStatus train(uint32_t link, const AmdDisplayDpLinkSetting& setting, const AmdDisplayUhbrTrainingOptions& options,
                                       AmdDisplayDpTrainingResult* result);
  // The preset the last training applied.
  [[nodiscard]] uint8_t preset() const { return preset_; }
  // The total wait of the last channel EQ and alignment phase, in microseconds.
  [[nodiscard]] uint64_t eq_wait_us() const { return eq_wait_us_; }

  static constexpr uint32_t kDpcdTrainingAuxRdInterval = 0x2216;
  static constexpr uint32_t kDpcdMainLinkChannelCodingSet = 0x108;
  static constexpr uint8_t kCoding128b132b = 0x02;
  static constexpr uint8_t kPatternTps1 = 1, kPatternTps2 = 2, kPatternTps2Cds = 3;

 private:
  struct Status {
    uint8_t lane[2];                   // 0x202, 0x203
    uint8_t align;                     // 0x204
    uint8_t sink;                      // 0x205
    uint8_t adjust[2];                 // 0x206, 0x207
  };
  [[nodiscard]] bool read_status(Status* status);
  [[nodiscard]] bool read_interval(uint32_t* interval_us);
  [[nodiscard]] uint8_t requested_preset(const Status& status, uint32_t lanes) const;
  [[nodiscard]] bool apply_preset(uint8_t preset, uint32_t lanes);

  AmdDisplayHpoDpLinkEncoder& encoder_;
  IAmdDisplayUhbrPhy& phy_;
  IDpcdAux& aux_;
  driver::ITimeSource& time_;
  uint8_t preset_ = 0;
  uint64_t eq_wait_us_ = 0;
};

// --- Retries (12.12 step 6) --------------------------------------------------------------------------------------------------------

// One training attempt, as the caller runs it on its link (PHY on at the setting, panel mode, then the 8b/10b or 128b/132b trainer).
class IAmdDisplayDpLinkAttempt {
 public:
  virtual AmdDisplayDpTrainingResult train(const AmdDisplayDpLinkSetting& setting) = 0;
  // The PHY off between attempts.
  virtual void link_off() = 0;

 protected:
  IAmdDisplayDpLinkAttempt() = default;
  ~IAmdDisplayDpLinkAttempt() = default;
};

struct AmdDisplayDpRetryPolicy {
  uint32_t attempts = 4;               // 4 when a stream is enabled
  bool fallback = true;                // fall back to lower settings between attempts
  uint64_t stream_kbps = 0;            // the stream's need: a trained link below it counts as a failure
  bool uhbr13_5_supported = true;      // the sink lists UHBR13.5 (DPCD 0x2215)
};
struct AmdDisplayDpRetryOutcome {
  AmdDisplayDpLinkSetting trained;     // the setting that trained (on Ok)
  AmdDisplayDpTrainingResult last = AmdDisplayDpTrainingResult::Abort;
  uint32_t failures = 0;
};
// Step 6: train at `requested`; on failure (or success below the stream's bandwidth) count it, stop after the last attempt or an abort
// (the PHY stays on), else turn the PHY off and either fall back (when allowed) or restart at the requested setting as a new attempt
// (without fallback, when nothing lower is left, after a success too slow for the stream, or at RBR x 1); wait 50 ms, plus 50 ms for each counted
// attempt. The loop ends after attempts x 10 failures. Ok with the trained setting, Failed when no attempt succeeded, BadArgument for an
// invalid requested setting or zero attempts.
[[nodiscard]] AmdDisplayStatus amd_display_dp_train_with_retries(IAmdDisplayDpLinkAttempt& attempt, driver::ITimeSource& time,
                                                                 const AmdDisplayDpLinkSetting& requested, const AmdDisplayDpRetryPolicy& policy,
                                                                 AmdDisplayDpRetryOutcome* outcome);

}  // namespace hardware::amd_display
