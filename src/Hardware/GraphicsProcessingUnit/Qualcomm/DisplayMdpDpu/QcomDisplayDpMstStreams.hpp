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

// DisplayPort MST streams on the Qualcomm DP controller: the order in which a stream is given its share of the link (DisplayMdpDpu.md
// 12.7.6) across the three parties that must agree on it:
//
//  1. the first branch device's VC payload table in its DPCD (step 5: PAYLOAD_ALLOCATE_SET 0x1c0, START_TIME_SLOT 0x1c1,
//     TIME_SLOT_COUNT 0x1c2, written in one AUX transaction, then PAYLOAD_TABLE_UPDATE_STATUS 0x2c0 bit 0 polled);
//  2. the source's time-slot and rate-governor registers (steps 2 and 3, `DpMst`);
//  3. the allocation change trigger (step 4: DP_MST_ACT, then 0x2c0 bit 1 "ACT handled" polled on the sink);
//  4. the branch devices further down the path, through ALLOCATE_PAYLOAD sideband messages (`IDpMstTopology`).
//
// The payload table is packed: a new payload starts right after the last one, and removing one moves every later payload down by its
// slot count (the sink does so itself; the source registers are rewritten to match, as step 2 asks). The DPCD addresses, MSTM_CAP /
// MSTM_CTRL bits and the "clear the whole table" request (VC 0, start 0, count 0x3f) are the DisplayPort DPCD layout (DP 1.2 2.9.3),
// not the document; the 5 ms x 30 polls and the PBN formulas are those of docs/Hardware/AMD/DisplayCore.Sequences.md 1.6, plus the
// 0.6 % PBN margin (status file, "Open gaps").
//
// The sideband transport (LINK_ADDRESS, ENUM_PATH_RESOURCES, ALLOCATE_PAYLOAD, CLEAR_PAYLOAD_ID_TABLE, the DOWN_REQ / DOWN_REP
// mailboxes) is vendor-neutral DisplayPort protocol the document does not describe: it is the shared topology layer requested in the
// status file (R2), reached through `IDpMstTopology`. Without one, `add_stream` answers NoTopology: a stream that only the first
// branch's table knows about would reach no monitor, so it is never reported as set up.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMst.hpp"

namespace hardware::qcom_display {

// The MST topology below the first branch device (integration request R2). Ports are the layer's own handles.
class IDpMstTopology {
 public:
  // ENUM_PATH_RESOURCES: the PBN the path to `port` can still carry.
  [[nodiscard]] virtual bool available_pbn(uint32_t port, uint32_t* pbn) = 0;
  // ALLOCATE_PAYLOAD for `vcpi` along the path to `port`; PBN 0 releases it. Sent after the ACT.
  [[nodiscard]] virtual bool allocate_payload(uint32_t port, uint8_t vcpi, uint32_t pbn) = 0;

 protected:
  IDpMstTopology() = default;
  ~IDpMstTopology() = default;
};

namespace dp_mst_dpcd {
inline constexpr uint32_t kMstmCap = 0x021, kMstmCtrl = 0x111, kPayloadAllocateSet = 0x1c0, kPayloadTableUpdateStatus = 0x2c0;
inline constexpr uint8_t kMstCap = 0x01;
inline constexpr uint8_t kMstEn = 0x01, kUpReqEn = 0x02, kUpstreamIsSrc = 0x04;
inline constexpr uint8_t kTableUpdated = 0x01, kActHandled = 0x02;
inline constexpr uint8_t kClearAllCount = 0x3f;
}  // namespace dp_mst_dpcd

// Payload bandwidth number of a mode: ceil(pixel kHz * bpp * 64 * 1006 / (54 * 8 * 1000 * 1000)), bpp in 1/16 units (so a DSC rate
// such as 8.5 bpp is 136). 0 for a zero input.
[[nodiscard]] uint32_t dp_mst_pbn(uint32_t pixel_khz, uint32_t bpp_x16);
// Time slots a PBN needs on a link: ceil(pbn * 54000 / (link_rate_khz * lanes)). 0 for a zero input.
[[nodiscard]] uint32_t dp_mst_slots_for_pbn(uint32_t pbn, uint32_t link_rate_khz, uint32_t lanes);

enum class DpMstStreamError : uint8_t {
  None, BadArgument, NotActive, NotMstCapable, AuxFailed, TableTimeout, ActTimeout, NoTopology, TopologyFailed, NoBandwidth, NoSlots,
  StreamBusy, NoStream,
};

struct DpMstStreamRequest {
  uint32_t port = 0;              // the topology's handle of the sink's port
  uint32_t pixel_khz = 0;
  uint32_t bpp = 0;               // whole bits per pixel, the compressed rate when DSC is on (step 3 takes whole bits)
  fixed::Fp dsc_overhead = 0;     // 0: none (12.7.7 step 7)
  fixed::Fp fec_overhead = 0;     // 0: none
};

struct DpMstStreamState {
  bool active = false;
  uint8_t vcpi = 0;
  uint32_t port = 0, pbn = 0;     // pbn: with the overheads, as allocated
  DpMstSlots slots;
};

class DpMstStreams {
 public:
  static constexpr uint32_t kPollUs = 5'000, kPolls = 30;

  DpMstStreams(DpMst& source, IDpcdAux& aux, driver::ITimeSource& time, IDpMstTopology* topology)
      : source_(source), aux_(aux), time_(time), topology_(topology) {}

  // On a trained link: MSTM_CAP checked, MSTM_CTRL = MST_EN | UP_REQ_EN | UPSTREAM_IS_SRC, the sink's payload table cleared, the
  // source put in MST mode (step 1). On failure MSTM_CTRL is written back to 0 and the source stays in SST.
  [[nodiscard]] DpMstStreamError begin(uint32_t link_rate_khz, uint32_t lanes);
  // Every stream removed, the source back in SST, MSTM_CTRL = 0. Returns the first failure but always finishes.
  DpMstStreamError end();
  bool active() const { return active_; }

  // Steps 1 to 4 above for `stream` (0..3). Every failure undoes what was done before it.
  [[nodiscard]] DpMstStreamError add_stream(uint8_t stream, const DpMstStreamRequest& request);
  // The reverse order: the sink's table entry removed (later payloads move down), the source registers rewritten to match, ACT, then
  // ALLOCATE_PAYLOAD with PBN 0. The stream is forgotten even when a step fails (the first failure is returned).
  DpMstStreamError remove_stream(uint8_t stream);
  const DpMstStreamState& stream(uint8_t index) const { return streams_[index < DpMst::kStreams ? index : 0]; }
  // The first slot after every payload (1 when there is none).
  uint32_t next_free_slot() const;

 private:
  [[nodiscard]] DpMstStreamError update_table(uint8_t vcpi, uint8_t start, uint8_t count);
  [[nodiscard]] DpMstStreamError wait_status(uint8_t bit, DpMstStreamError timeout);
  [[nodiscard]] DpMstStreamError trigger_act();
  [[nodiscard]] DpMstStreamError write_source(const DpMstSlots (&slots)[DpMst::kStreams]);
  void current_slots(DpMstSlots (&out)[DpMst::kStreams]) const;

  DpMst& source_;
  IDpcdAux& aux_;
  driver::ITimeSource& time_;
  IDpMstTopology* topology_;
  DpMstStreamState streams_[DpMst::kStreams] = {};
  uint32_t link_rate_khz_ = 0, lanes_ = 0;
  bool active_ = false;
};

}  // namespace hardware::qcom_display
