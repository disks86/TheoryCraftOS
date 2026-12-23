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

// DisplayPort on the SORs of the display (docs/Hardware/Nvidia/DisplayEvo.md 12.7, 12.4.3): the SOR's DP registers for every
// implementation (lane map, link rate and lane setup, lane power, training patterns, drive levels, the GF119+ SST watermark and blanking
// symbols, DP audio, MST time slots), the arithmetic of 12.7.4.2 (drive clamping), 12.7.5 (bpc) and 12.7.7 (SST watermark), and the link
// training of 12.7.4 over the sink's DPCD with LTTPRs, the VBIOS DP scripts, rate lists and drive table; the enable and disable of 12.7.5
// with the fall-back to lower link configurations, and the first-start "disable link training" script of 12.4.3.
//
// Locking: every call does read-modify-writes on the SOR's registers, talks to the sink over AUX and may sleep (2 s polls, training
// delays, VBIOS scripts); the owner serializes the calls for one SOR and makes them from a context that can sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

class NvEvoPanelPower;

// DPCD link-rate codes (12.7.3): the rate in units of 0.27 Gb/s per lane.
namespace dp_bw {
inline constexpr uint8_t kRbr = 0x06, kEdp216 = 0x08, kEdp243 = 0x09, kHbr = 0x0a, kEdp324 = 0x0c, kEdp432 = 0x10, kHbr2 = 0x14, kHbr3 = 0x1e;
}
constexpr bool nv_evo_dp_bw_valid(uint32_t bw) {
  return bw == dp_bw::kRbr || bw == dp_bw::kEdp216 || bw == dp_bw::kEdp243 || bw == dp_bw::kHbr || bw == dp_bw::kEdp324 ||
         bw == dp_bw::kEdp432 || bw == dp_bw::kHbr2 || bw == dp_bw::kHbr3;
}
constexpr bool nv_evo_dp_lanes_valid(uint32_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

// Training patterns as the source and the sink number them (12.7.4.1): 0 off, 1 to 4 = TPS1 to TPS4.
namespace dp_pattern {
inline constexpr uint8_t kOff = 0, kTps1 = 1, kTps2 = 2, kTps3 = 3, kTps4 = 4;
}

// One lane after the clamping of 12.7.4.2 step 2.
struct NvEvoDpLaneDrive {
  uint8_t lane_set = 0;      // TRAINING_LANEx_SET: pe << 3 | vs, with the max-swing (bit 2) and max-pre-emphasis (bit 5) flags
  uint8_t pc2_set = 0;       // the lane's post-cursor2 nibble (bits 1:0 level, bit 2 "max reached")
  uint8_t swing = 0;         // the values without flags, for the VBIOS lookup
  uint8_t pre_emphasis = 0;
  uint8_t post_cursor2 = 0;
};
// The sink's per-lane request (swing and pre-emphasis 2 bits each, post-cursor2 2 bits) clamped as 12.7.4.2 step 2 says.
constexpr NvEvoDpLaneDrive nv_evo_dp_clamp(uint8_t swing, uint8_t pre_emphasis, uint8_t post_cursor2) {
  NvEvoDpLaneDrive d;
  uint32_t vs = swing & 3u, pe = pre_emphasis & 3u, pc = post_cursor2 & 3u;
  uint32_t pe_bits = pe, vs_bits = vs, pc_bits = pc;
  if (pc >= 3) pc_bits = 3u | 4u;
  if (pe >= 3) {
    pe = 3;
    pe_bits = 3u | 4u;   // lands at bit 5 of the lane byte: maximum pre-emphasis reached
    vs = 0;
    vs_bits = 0;
  } else if (vs >= 3 - pe) {
    vs = 3 - pe;
    vs_bits = vs | 4u;   // maximum swing reached
  }
  d.lane_set = static_cast<uint8_t>(pe_bits << 3 | vs_bits);
  d.pc2_set = static_cast<uint8_t>(pc_bits);
  d.swing = static_cast<uint8_t>(vs);
  d.pre_emphasis = static_cast<uint8_t>(pe);
  d.post_cursor2 = static_cast<uint8_t>(pc);
  return d;
}

// 12.7.5: the bits per colour for a DP mode. Starts at the sink's maximum (at most 10; an odd value is taken down to the even one below)
// and steps down by 2 while clock_kHz * bpc * 3 / 8 exceeds lanes * bw * 27000 kB/s. BadArgument for a sink maximum below 6 or a lane
// count or rate the link cannot have; NoSpace when even 6 bpc does not fit the link.
[[nodiscard]] NvEvoStatus nv_evo_dp_choose_bpc(uint32_t pixel_khz, uint32_t sink_max_bpc, uint32_t lanes, uint32_t bw, uint32_t& bpc);

// 12.7.7: the GF119+ SST watermark and the blanking symbols the client computes.
struct NvEvoDpSstInput {
  uint64_t pixel_hz = 0;
  uint32_t bw = 0;               // DPCD link-rate code
  uint32_t lanes = 0;
  uint32_t depth_bits = 0;       // bits per pixel
  bool enhanced_framing = false;
  uint32_t h_active = 0;         // hdisplay
  uint32_t h_total = 0;
  bool increased = false;        // the GPU needs the increased watermark values (reported by GSP-RM, 12.7.7)
};
struct NvEvoDpSst {
  uint32_t watermark = 0;
  uint32_t h_symbols = 0;
  uint32_t v_symbols = 0;
};
// BadArgument (mode rejected, nothing to program) when the stream needs the whole link or more, the watermark is above 39 or above the
// symbols per line, the horizontal blank is shorter than the minimum blanking, or the active width is 60 pixels or less.
[[nodiscard]] NvEvoStatus nv_evo_dp_sst(const NvEvoDpSstInput& in, NvEvoDpSst& out);

// The SOR's DisplayPort registers (12.7.1 to 12.7.3, 12.7.7, 12.7.8, L8 audio).
class NvEvoDpSor {
 public:
  static constexpr uint64_t kTimeoutUs = 2'000'000, kPollUs = 100, kTu102LinkDelayUs = 40'000;

  // `gsp_rm`: GSP-RM owns DP link training and OR control (3.3): every call answers GspOwned.
  NvEvoDpSor(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, bool gsp_rm = false);

  // The physical lane mask of the first `lanes` logical lanes (12.7.1, 12.7.2 DP_LANE_POWER).
  uint32_t physical_lanes(uint32_t lanes) const;

  // 12.7.3 "links": link rate and lane setup of SOR `sor` on sublink `link_mask` (bit 0 = A). `mst` sets DP_CTRL bit 30 (GF119+;
  // BadArgument before). BadArgument for an unknown rate code or lane count.
  [[nodiscard]] NvEvoStatus links(uint32_t sor, uint8_t link_mask, uint32_t bw, uint32_t lanes, bool enhanced_framing, bool mst);
  // 12.7.3 "power": powers the first `lanes` lanes (0 powers them all down), then triggers and waits (2 s) for the trigger to clear.
  [[nodiscard]] NvEvoStatus power(uint32_t sor, uint8_t link_mask, uint32_t lanes);
  // 12.7.4.1 step 1: the training pattern (dp_pattern). Unsupported for a pattern the SOR cannot send (G94 to GF116: TPS1 and TPS2;
  // GF119 to GK1xx: up to TPS3; GM107+: TPS4).
  [[nodiscard]] NvEvoStatus pattern(uint32_t sor, uint8_t link_mask, uint8_t pattern);
  // 12.7.4.2 step 3: drive current, pre-emphasis, post-cursor2 (GF119+) and TX pull-up of logical lane `lane`.
  [[nodiscard]] NvEvoStatus drive(uint32_t sor, uint8_t link_mask, uint32_t lane, const NvEvoDpDriveLevel& level);
  // 12.7.7 step 6: watermark and blanking symbols of head `head` (GF119+; Unsupported before, where the supervisor computes them).
  [[nodiscard]] NvEvoStatus sst(uint32_t head, const NvEvoDpSst& values);
  // DP audio enable (12.7.2): GT215 to GF116 per SOR, GF119+ per head; then waits (2 s) for bit 31 to clear. Unsupported without HDA.
  [[nodiscard]] NvEvoStatus audio(uint32_t sor, uint32_t head, bool enable);
  // 12.7.8: the MST time slots of head `head`'s stream (GF119+). BadArgument for a slot or count above 63.
  [[nodiscard]] NvEvoStatus vcpi(uint32_t head, uint32_t start_slot, uint32_t slot_count, uint16_t pbn, uint16_t aligned_pbn);

  const NvEvoChip& chip() const { return chip_; }

 private:
  [[nodiscard]] NvEvoStatus usable(uint32_t sor) const;
  [[nodiscard]] NvEvoStatus head_usable(uint32_t head) const;
  [[nodiscard]] NvEvoStatus wait_clear(uint32_t reg);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
  bool gsp_rm_;
};

// The sink's receiver capabilities and the LTTPR capabilities (12.7.4 inputs).
struct NvEvoDpSinkCaps {
  uint8_t dpcd[16] = {};    // DPCD 0x000 to 0x00f
  uint8_t lttpr[8] = {};    // DPCD 0xf0000 to 0xf0007 (zero when the sink has no LTTPR field)
  uint32_t lttprs = 0;      // LTTPRs in non-transparent mode, 0 to 8

  uint8_t revision() const { return dpcd[0]; }
  uint8_t max_bw() const { return dpcd[1]; }
  uint8_t max_lanes() const { return dpcd[2] & 0x1fu; }
  bool enhanced_framing() const { return (dpcd[2] & 0x80u) != 0; }
  bool tps3() const { return (dpcd[2] & 0x40u) != 0; }
  bool tps4() const { return (dpcd[3] & 0x80u) != 0; }
  bool downspread() const { return (dpcd[3] & 0x01u) != 0; }
  uint8_t aux_rd_interval() const { return dpcd[0xe] & 0x7fu; }
};

// Reads DPCD 0x000..0x00f and the LTTPR field (0xf0000..0xf0007). When the LTTPR field revision is 1.4 or later, puts the repeaters in
// transparent mode (0xf0003 = 0x55) and, when there are any (0xf0002, one-hot: 0x80 = 1 to 0x01 = 8), in non-transparent mode (0xaa),
// so that each can be trained (12.7.4 step 6). `lttpr_training` false (a source that cannot send TPS4, which repeater training needs)
// leaves them transparent. BusError when the receiver capabilities cannot be read; an unreadable LTTPR field means no LTTPRs.
[[nodiscard]] NvEvoStatus nv_evo_dp_read_caps(IDpcdAux& aux, bool lttpr_training, NvEvoDpSinkCaps& out);

struct NvEvoDpTrainRequest {
  NvEvoDpOutputKey key;          // or_index = the SOR, link = its sublink mask
  uint32_t bw = 0;
  uint32_t lanes = 0;
  int32_t rate_index = -1;       // eDP 1.4 indexed rate (LINK_RATE_SET), -1 for a rate given by bw
  bool post_lt_adjust = false;   // grant the sink's post-LT adjust request (LANE_COUNT_SET bit 5)
  bool mst = false;
};
struct NvEvoDpTrainResult {
  bool cr_done = false;
  bool eq_done = false;
  uint32_t failed_hop = 0;       // the repeater (1 to 8) or 0 (the sink) where training stopped
  uint32_t cr_loops = 0;         // drive/status rounds, summed over the hops
  uint32_t eq_loops = 0;
  uint8_t eq_pattern = 0;        // the channel-equalisation pattern used for the sink
  uint8_t lane_set[4] = {};      // the last TRAINING_LANEx_SET values
};

// The link configurations of 12.7.4 step 8 that carry a mode: the limits of the sink, the DCB entry (0 = none) and the LTTPRs, the bpc
// chosen for the fastest of them (nv_evo_dp_choose_bpc), then every rate and lane count that carries pixel_khz at that bpc, from the most
// bandwidth down (more lanes first on a tie). NoSpace when none does; BadArgument for a zero clock or a sink below 6 bpc. Shared by the
// host's enable and the GSP-RM engine, which hands each configuration to RM's link training in turn.
struct NvEvoDpLinkChoice {
  uint8_t bw = 0;
  uint8_t lanes = 0;
};
inline constexpr uint32_t kNvEvoDpMaxLinkChoices = 12;
[[nodiscard]] NvEvoStatus nv_evo_dp_link_configs(const NvEvoDpSinkCaps& caps, uint32_t dcb_max_bw, uint32_t dcb_max_lanes, uint32_t pixel_khz,
                                                 uint32_t sink_max_bpc, NvEvoDpLinkChoice (&out)[kNvEvoDpMaxLinkChoices], uint32_t& count,
                                                 uint32_t& bpc);

// The enable of 12.7.5: what the output can do and what the mode needs.
struct NvEvoDpEnableRequest {
  NvEvoDpOutputKey key;
  uint8_t dcb_max_bw = 0;        // the DCB entry's limits (0 = none)
  uint8_t dcb_max_lanes = 0;
  bool edp = false;              // power the panel first (12.6.4)
  uint32_t pixel_khz = 0;
  uint32_t sink_max_bpc = 8;     // from the EDID
  bool mst = false;
};
struct NvEvoDpEnableResult {
  uint32_t bw = 0;
  uint32_t lanes = 0;
  uint32_t bpc = 0;
  uint8_t protocol = 0;          // sor_protocol::kDpA or kDpB, for SOR_SET_CONTROL
  uint8_t depth = 0;             // the EVO depth code (2 18 bpp, 5 24 bpp, 6 30 bpp)
  uint32_t attempts = 0;         // link configurations tried
  NvEvoDpSinkCaps caps;
};

class NvEvoDpTrainer {
 public:
  static constexpr uint32_t kCrTries = 5, kEqTries = 6, kMaxLttprs = 8, kMaxListWalk = 4;
  static constexpr uint64_t kCrDefaultUs = 100, kEqDefaultUs = 400, kIntervalUnitUs = 4000;

  NvEvoDpTrainer(NvEvoDpSor& sor, IDpcdAux& aux, INvEvoBios& bios, driver::ITimeSource& time);

  // One link configuration through 12.7.4 steps 1 to 7. Ok when every hop trained; TrainingFailed when one did not (the caller may try a
  // lower configuration, step 8); BusError for an AUX failure; another status from the SOR or a VBIOS script.
  [[nodiscard]] NvEvoStatus train(const NvEvoDpSinkCaps& caps, const NvEvoDpTrainRequest& request, NvEvoDpTrainResult& result);
  // 12.7.4 step 9 and 12.7.5 disable (after SOR_SET_CONTROL owner 0): runs DP script 4 and marks the link off.
  [[nodiscard]] NvEvoStatus link_off(const NvEvoDpOutputKey& key);
  // 12.4.3: at first start, an output that is routed but has no head armed gets its "disable link training" script. `ran` says whether
  // it was run.
  [[nodiscard]] NvEvoStatus first_start(const NvEvoDpOutputKey& key, bool routed, bool head_armed, bool& ran);
  // 12.7.5 enable: panel power for eDP (`panel` may be null), the capabilities, bpc, then every link configuration that carries the mode
  // from the fastest down until one trains. NoSpace when no configuration carries the mode; TrainingFailed when none trained.
  [[nodiscard]] NvEvoStatus enable(const NvEvoDpEnableRequest& request, NvEvoPanelPower* panel, NvEvoDpEnableResult& result);

  // The trained link (0 lanes = off).
  uint32_t lanes() const { return lanes_; }
  uint32_t bw() const { return bw_; }

 private:
  [[nodiscard]] NvEvoStatus run_rate_lists(const NvEvoDpOutputKey& key, uint32_t bw);
  [[nodiscard]] NvEvoStatus set_pattern(const NvEvoDpTrainRequest& r, uint32_t hop, uint8_t pattern);
  [[nodiscard]] NvEvoStatus sense(uint32_t hop, bool pc2, uint64_t delay_us, uint8_t (&status)[3], uint8_t (&adjust)[2], uint8_t& pc2_request);
  [[nodiscard]] NvEvoStatus drive(const NvEvoDpTrainRequest& r, uint32_t hop, uint32_t hops, bool pc2, const uint8_t (&adjust)[2],
                                  uint8_t pc2_request, uint8_t (&lane_set)[4]);
  [[nodiscard]] NvEvoStatus train_cr(const NvEvoDpSinkCaps& caps, const NvEvoDpTrainRequest& r, uint32_t hop, NvEvoDpTrainResult& result,
                                     bool& done);
  [[nodiscard]] NvEvoStatus train_eq(const NvEvoDpSinkCaps& caps, const NvEvoDpTrainRequest& r, uint32_t hop, NvEvoDpTrainResult& result,
                                     bool& done);
  [[nodiscard]] NvEvoStatus read(uint32_t address, ByteView out);
  [[nodiscard]] NvEvoStatus write(uint32_t address, ConstByteView data);

  NvEvoDpSor& sor_;
  IDpcdAux& aux_;
  INvEvoBios& bios_;
  driver::ITimeSource& time_;
  uint32_t lanes_ = 0;
  uint32_t bw_ = 0;
  uint8_t lane_set_[4] = {};
};

// DPCD addresses of hop `hop` (0 = the sink, r = LTTPR r): 12.7.4.1 and 12.7.4.2.
constexpr uint32_t nv_evo_dp_pattern_addr(uint32_t hop) { return hop == 0 ? 0x102u : 0xf0010u + (hop - 1) * 0x50u; }
constexpr uint32_t nv_evo_dp_lane_set_addr(uint32_t hop) { return hop == 0 ? 0x103u : 0xf0011u + (hop - 1) * 0x50u; }
constexpr uint32_t nv_evo_dp_status_addr(uint32_t hop) { return hop == 0 ? 0x202u : 0xf0030u + (hop - 1) * 0x50u; }
constexpr uint32_t nv_evo_dp_adjust_addr(uint32_t hop) { return hop == 0 ? 0x206u : 0xf0033u + (hop - 1) * 0x50u; }
constexpr uint32_t nv_evo_dp_interval_addr(uint32_t hop) { return 0xf0020u + (hop - 1) * 0x50u; }

}  // namespace hardware::nv_evo
