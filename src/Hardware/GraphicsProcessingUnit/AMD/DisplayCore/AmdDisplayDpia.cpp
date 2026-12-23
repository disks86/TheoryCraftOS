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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpia.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAux.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLttpr.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using Res = AmdDisplayDpTrainingResult;

constexpr uint8_t kQueryHpdPayload = 12;       // dmub_rb_cmd_query_hpd_state: 16 bytes
constexpr uint8_t kDigControlPayload = 16;     // dmub_rb_cmd_dig1_dpia_control: 20 bytes
constexpr uint8_t kSmallPayload = 4;           // set_config_access, mst_alloc_slots, tps_notification, dpia_hpd_int_enable: 8 bytes
constexpr uint8_t kSetConfigRequestPayload = 8;   // dmub_rb_cmd_set_config_request: 12 bytes
constexpr uint8_t kDigModeSst = 0, kDigModeMst = 5;
constexpr uint8_t kMaxMstSlots = 63;
constexpr uint32_t kDpiaBwNotifyType = 0;      // DPIA_NOTIFY__BW_ALLOCATION
constexpr uint64_t kKbpsPerGbps = 1'000'000;
constexpr uint32_t kMtpSlots = 64;

// DPCD bits (DisplayPort 1.4, as the other trainers of the unit use them).
constexpr uint8_t kCapEnhancedFraming = 0x80, kCapTps3 = 0x40;   // 0x002
constexpr uint8_t kCapTps4 = 0x80, kCapDownspread = 0x01;        // 0x003
constexpr uint8_t kEnhancedFraming = 0x80, kDownspread05 = 0x10, kCoding8b10b = 0x01, kFecReady = 0x01;
constexpr uint8_t kIntervalMask = 0x7F;
constexpr uint32_t kIntervalUnitUs = 4000, kCrWithByteUs = 400, kEqDefaultUs = 400, kCrDefaultUs = 100;
constexpr uint8_t kRevision12 = 0x12;
constexpr uint8_t kLaneCrDone = 0x1, kLaneEqDone = 0x2, kLaneSymbolLocked = 0x4, kInterlaneAlignDone = 0x01;
constexpr uint8_t kScramblingDisable = 0x20, kPatternTps4 = 0x07;

void put32(ByteView out, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[offset + i] = uint8_t(value >> (8 * i));
}
uint32_t get32(ConstByteView in, uint64_t offset) {
  return uint32_t(in[offset]) | uint32_t(in[offset + 1]) << 8 | uint32_t(in[offset + 2]) << 16 | uint32_t(in[offset + 3]) << 24;
}
bool finished(ConstByteView reply) { return (get32(reply, 0) & kDmubHeaderRetStatus) != 0; }

bool start(ByteView command64, uint8_t type, uint8_t sub_type, uint8_t payload) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put32(command64, 0, dmub_command_header(type, sub_type, payload));
  return true;
}

bool rate_code_8b10b(uint8_t code) { return code == 0x06 || code == 0x0A || code == 0x14 || code == 0x1E; }

uint8_t lane_nibble(const uint8_t* bytes, uint32_t lane) { return uint8_t((bytes[lane / 2] >> (4 * (lane % 2))) & 0xF); }
uint32_t lanes_with(const uint8_t* status, uint32_t lanes, uint8_t bits) {
  uint32_t count = 0;
  for (uint32_t lane = 0; lane < lanes; ++lane) count += (lane_nibble(status, lane) & bits) == bits;
  return count;
}
// The lane groups the fallback uses: no lane, lane 0 only, lanes 0 and 1.
Res cr_failure(const uint8_t* status, uint32_t lanes) {
  if ((lane_nibble(status, 0) & kLaneCrDone) == 0) return Res::CrFailLane0;
  if (lanes > 1 && (lane_nibble(status, 1) & kLaneCrDone) == 0) return Res::CrFailLane1;
  return Res::CrFailLane23;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------- DMUB commands

bool dmub_build_query_hpd_state(ByteView c, uint8_t instance, DmubAuxChannel channel) {
  if (!start(c, kDmubCmdQueryHpdState, 0, kQueryHpdPayload)) [[unlikely]] return false;
  c[4] = instance;
  put32(c, 8, uint32_t(channel));
  return true;
}

bool dmub_parse_query_hpd_state(ConstByteView r, bool* connected, DmubAuxResult* status) {
  if (r.size() < kDmubCommandBytes || r[0] != kDmubCmdQueryHpdState || !finished(r)) [[unlikely]] return false;
  const uint32_t code = get32(r, 0xC);
  if (code > uint32_t(DmubAuxResult::ProtocolError)) [[unlikely]] return false;
  *connected = r[5] == 1;
  *status = DmubAuxResult(code);
  return true;
}

bool dmub_build_dpia_dig_control(ByteView c, const AmdDpiaDigControl& d) {
  if ((d.lanes != 1 && d.lanes != 2 && d.lanes != 4) || !rate_code_8b10b(d.rate_code)) [[unlikely]] return false;
  if (!start(c, kDmubCmdDpia, kDmubDpiaDig1DpiaControl, kDigControlPayload)) [[unlikely]] return false;
  c[4] = d.dig;
  c[5] = uint8_t(d.action);
  c[6] = d.mst ? kDigModeMst : kDigModeSst;
  c[7] = d.lanes;
  put32(c, 8, uint32_t(d.rate_code) * 27000 / 10);   // symbol clock in 10 kHz
  c[12] = kAmdDpiaHpdSelectNone;
  c[13] = d.front_ends;
  c[14] = d.dpia;
  c[15] = d.fec_ready ? 1 : 0;
  return true;
}

bool dmub_build_dpia_mst_alloc_slots(ByteView c, uint8_t instance, uint8_t slots) {
  if (slots > kMaxMstSlots) [[unlikely]] return false;
  if (!start(c, kDmubCmdDpia, kDmubDpiaMstAllocSlots, kSmallPayload)) [[unlikely]] return false;
  c[4] = slots;
  c[5] = instance;
  return true;
}

AmdDisplayStatus dmub_parse_dpia_mst_alloc_slots(ConstByteView r, uint8_t* in_use) {
  if (r.size() < kDmubCommandBytes || r[0] != kDmubCmdDpia || r[1] != kDmubDpiaMstAllocSlots) [[unlikely]] return S::BadArgument;
  if (!finished(r)) [[unlikely]] return S::Failed;
  *in_use = r[7];
  if (r[6] == 2) [[unlikely]] return S::NotSupported;   // MST is not enabled in the DPIA
  if (r[6] == 3) [[unlikely]] return S::Failed;         // the slots in use differ from the earlier allocation
  return S::Ok;
}

bool dmub_build_dpia_set_config_access(ByteView c, uint8_t instance, uint8_t type, uint8_t data) {
  if (!start(c, kDmubCmdDpia, kDmubDpiaSetConfigAccess, kSmallPayload)) [[unlikely]] return false;
  c[4] = type;
  c[5] = data;
  c[6] = instance;
  return true;
}

bool dmub_build_dpia_set_config_request(ByteView c, uint8_t instance, uint8_t type, uint32_t data) {
  if (!start(c, kDmubCmdDpia, kDmubDpiaSetConfigRequest, kSetConfigRequestPayload)) [[unlikely]] return false;
  c[4] = instance;
  c[6] = type;
  put32(c, 8, data);
  return true;
}

bool dmub_parse_dpia_set_config(ConstByteView r, bool* complete, DmubSetConfigStatus* status) {
  if (r.size() < kDmubCommandBytes || r[0] != kDmubCmdDpia) [[unlikely]] return false;
  uint8_t immediate = 0;
  if (r[1] == kDmubDpiaSetConfigAccess) immediate = r[7];
  else if (r[1] == kDmubDpiaSetConfigRequest) immediate = r[5];
  else [[unlikely]] return false;
  *complete = finished(r);
  if (!*complete) return true;   // the answer comes through outbox1
  if (immediate > uint8_t(DmubSetConfigStatus::UnknownError)) [[unlikely]] return false;
  *status = DmubSetConfigStatus(immediate);
  return true;
}

bool dmub_build_dpia_tps_notification(ByteView c, uint8_t instance, uint8_t tps) {
  if (!start(c, kDmubCmdDpia, kDmubDpiaSetTpsNotification, kSmallPayload)) [[unlikely]] return false;
  c[4] = instance;
  c[5] = tps;
  return true;
}

bool dmub_build_dpia_hpd_int_enable(ByteView c, bool enable) {
  if (!start(c, kDmubCmdDpiaHpdIntEnable, 0, kSmallPayload)) [[unlikely]] return false;
  put32(c, 4, enable ? 1 : 0);
  return true;
}

bool dmub_parse_dpia_notification(ConstByteView s, DmubDpiaNotification* out) {
  if (s.size() < kDmubCommandBytes) [[unlikely]] return false;
  DmubDpiaNotification n;
  if (s[0] == kDmubOutSetConfigReply) {
    if (s[5] > uint8_t(DmubSetConfigStatus::UnknownError)) [[unlikely]] return false;
    n.kind = DmubDpiaNotification::Kind::SetConfigReply;
    n.instance = s[4];
    n.set_config = DmubSetConfigStatus(s[5]);
    *out = n;
    return true;
  }
  if (s[0] != kDmubOutDpiaNotification || get32(s, 8) != kDpiaBwNotifyType) [[unlikely]] return false;
  n.kind = DmubDpiaNotification::Kind::BandwidthAllocation;
  n.instance = s[4];
  const uint32_t flags = uint32_t(s[12]) | uint32_t(s[13]) << 8;
  DmubDpiaBwNotification& b = n.bandwidth;
  b.cm_bw_alloc_support = (flags & 0x01) != 0;
  b.request_failed = (flags & 0x02) != 0;
  b.request_succeeded = (flags & 0x04) != 0;
  b.estimate_changed = (flags & 0x08) != 0;
  b.capability_changed = (flags & 0x10) != 0;
  b.cm_id = s[14];
  b.group_id = s[15];
  b.granularity = s[16];
  b.estimated = s[17];
  b.allocated = s[18];
  *out = n;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- 7.1, 7.2

AmdDisplayStatus amd_dpia_read_tunnel_caps(IDpcdAux& aux, AmdDpiaTunnelCaps* caps) {
  AmdDpiaTunnelCaps c;
  uint8_t head[3] = {};
  uint8_t cm[2] = {};
  if (!aux.dpcd_read(kDpiaTunnelingCaps, ByteView(head, 3)) || !aux.dpcd_read(kDpiaRouterTopologyId, ByteView(c.topology_id, kDpiaRouterTopologyIdBytes)) ||
      !aux.dpcd_read(kDpiaDriverBwCapability, ByteView(cm, 2))) [[unlikely]]
    return S::Failed;
  c.tunneling = (head[0] & 0x01) != 0;
  c.panel_replay_optimization = (head[0] & 0x40) != 0;
  c.bw_allocation = (head[0] & 0x80) != 0;
  c.dpia_number = uint8_t(head[1] & 0x3F);
  c.cm_id = uint8_t(head[2] & 0x0F);
  c.cm_bw_allocation = (cm[0] & 0x80) != 0;
  c.group_id = uint8_t(cm[1] & 0x07);
  *caps = c;
  return S::Ok;
}

uint32_t amd_dpia_granularity_divisor(uint8_t raw) {
  constexpr uint32_t kDivisors[4] = {4, 2, 1, 0};
  return kDivisors[raw & 0x3];
}

bool AmdDisplayDpiaBandwidth::read_granularity() {
  uint8_t raw = 0;
  if (!read_byte(kDpiaBwGranularity, &raw)) [[unlikely]] return false;
  const uint32_t divisor = amd_dpia_granularity_divisor(raw);
  if (divisor == 0) [[unlikely]] return false;
  divisor_ = divisor;
  return true;
}

AmdDisplayStatus AmdDisplayDpiaBandwidth::enable(const AmdDpiaTunnelCaps& caps) {
  if (!caps.bw_allocation || !caps.cm_bw_allocation) return S::NotSupported;
  enabled_ = false;
  uint8_t estimate = 0, rate = 0, lanes = 0;
  if (!write_byte(kDpiaBwAllocModeControl, kDpiaBwAllocEnable) || !read_granularity() || !read_byte(kDpiaEstimatedBw, &estimate) ||
      !read_byte(kDpiaMaxLinkRate, &rate) || !read_byte(kDpiaMaxLaneCount, &lanes)) [[unlikely]]
    return S::Failed;
  estimated_ = estimate;
  max_rate_ = rate;
  max_lanes_ = uint8_t(lanes & 0x1F);
  allocated_ = 0;
  requested_ = 0;
  enabled_ = true;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDpiaBandwidth::write_request(uint32_t units) {
  const uint8_t value = uint8_t(units);
  if (!write_byte(kDpiaRequestedBw, value)) [[unlikely]] return S::Failed;
  requested_ = value;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDpiaBandwidth::request(uint64_t kbps, uint32_t* units) {
  if (!enabled_) [[unlikely]] return S::NotSupported;
  // ceil(kbps x divisor / 10^6), capped at the estimate (the cap also keeps the product from wrapping).
  const uint64_t limit = (uint64_t(estimated_) * kKbpsPerGbps) / divisor_ + 1;
  const uint64_t wanted = kbps < limit ? (kbps * divisor_ + kKbpsPerGbps - 1) / kKbpsPerGbps : estimated_;
  const uint32_t value = uint32_t(wanted < estimated_ ? wanted : estimated_);
  const AmdDisplayStatus status = write_request(value);
  if (units != nullptr) *units = value;
  return status;
}

AmdDisplayStatus AmdDisplayDpiaBandwidth::handle_irq(uint8_t* status_out) {
  if (!enabled_) [[unlikely]] return S::NotSupported;
  uint8_t status = 0;
  if (!read_byte(kDpiaTunnelingStatus, &status)) [[unlikely]] return S::Failed;
  if (status_out != nullptr) *status_out = status;
  if ((status & kDpiaStatusRequestFailed) && write_request(estimated_) != S::Ok) [[unlikely]] return S::Failed;
  if ((status & kDpiaStatusCapabilityChanged) && !read_granularity()) [[unlikely]] return S::Failed;
  if ((status & kDpiaStatusEstimateChanged) && !read_byte(kDpiaEstimatedBw, &estimated_)) [[unlikely]] return S::Failed;
  if ((status & kDpiaStatusRequestSucceeded) && !read_byte(kDpiaAllocatedBw, &allocated_)) [[unlikely]] return S::Failed;
  if (!write_byte(kDpiaTunnelingStatus, status)) [[unlikely]] return S::Failed;   // write back to clear
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDpiaBandwidth::handle_notification(const DmubDpiaBwNotification& n) {
  if (!enabled_) [[unlikely]] return S::NotSupported;
  if (n.capability_changed) {
    const uint32_t divisor = amd_dpia_granularity_divisor(n.granularity);
    if (divisor == 0) [[unlikely]] return S::Failed;
    divisor_ = divisor;
  }
  if (n.estimate_changed) estimated_ = n.estimated;
  if (n.request_succeeded) allocated_ = n.allocated;
  if (n.request_failed) return write_request(estimated_);
  return S::Ok;
}

bool amd_dpia_validate_bandwidth(ArrayView<const AmdDpiaValidation> dpias) {
  struct Router {
    uint8_t cm_id;
    uint32_t count;
    uint64_t required, allocated, estimated, remaining;
  };
  Router routers[kAmdDpiaMaxRouters] = {};
  uint32_t used = 0;
  for (const AmdDpiaValidation& d : dpias) {
    if (d.divisor == 0) [[unlikely]] return false;
    uint64_t need = d.required_kbps;
    if (d.mst_8b10b) need += (d.link_kbps + kMtpSlots - 1) / kMtpSlots;   // the MTP header slot
    const uint64_t step = kKbpsPerGbps / d.divisor;
    const uint64_t rounded = (need + step - 1) / step * step;
    Router* r = nullptr;
    for (uint32_t i = 0; i < used; ++i) {
      if (routers[i].cm_id == d.cm_id) r = &routers[i];
    }
    if (r == nullptr) {
      if (used == kAmdDpiaMaxRouters) [[unlikely]] return false;
      r = &routers[used++];
      r->cm_id = d.cm_id;
    }
    const uint64_t remaining = d.estimated_kbps > d.allocated_kbps ? d.estimated_kbps - d.allocated_kbps : 0;
    r->count++;
    r->required += rounded;
    r->allocated += d.allocated_kbps;
    r->estimated = d.estimated_kbps > r->estimated ? d.estimated_kbps : r->estimated;
    r->remaining = remaining > r->remaining ? remaining : r->remaining;
  }
  for (uint32_t i = 0; i < used; ++i) {
    const Router& r = routers[i];
    const uint64_t total = (r.count == 1 || r.allocated == 0) ? r.estimated : r.allocated + r.remaining;
    if (r.required > total) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- DMUB transport

bool AmdDisplayDpiaDmub::set_config(uint8_t instance, uint8_t type, uint8_t data, DmubSetConfigStatus* status) {
  *status = DmubSetConfigStatus::UnknownError;
  uint8_t command[kDmubCommandBytes];
  uint8_t reply[kDmubCommandBytes];
  const ByteView cmd(command, sizeof(command));
  const bool built = options_.set_config_request ? dmub_build_dpia_set_config_request(cmd, instance, type, data)
                                                 : dmub_build_dpia_set_config_access(cmd, instance, type, data);
  if (!built || dmub_.execute(ConstByteView(cmd), ByteView(reply, sizeof(reply))) != DmubStatus::Ok) [[unlikely]] return false;
  bool complete = false;
  DmubSetConfigStatus immediate = DmubSetConfigStatus::Pending;
  if (!dmub_parse_dpia_set_config(ConstByteView(reply, sizeof(reply)), &complete, &immediate)) [[unlikely]] return false;
  if (complete) {
    *status = immediate;
    return true;
  }
  return wait_reply(instance, status);
}

bool AmdDisplayDpiaDmub::wait_reply(uint8_t instance, DmubSetConfigStatus* status) {
  constexpr uint32_t kBatch = 8;
  uint8_t slots[kBatch * kDmubCommandBytes];
  const uint64_t begin = time_.now_us();
  for (;;) {
    uint32_t count = 0;
    if (dmub_.read_outbox1(ByteView(slots, sizeof(slots)), &count) != DmubStatus::Ok) [[unlikely]] return false;
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
      const ConstByteView slot(slots + uint64_t(i) * kDmubCommandBytes, kDmubCommandBytes);
      DmubDpiaNotification n;
      if (!found && slot[0] == kDmubOutSetConfigReply && dmub_parse_dpia_notification(slot, &n) && n.instance == instance) {
        *status = n.set_config;
        found = true;
        continue;
      }
      sink_.deliver(slot);   // everything else belongs to someone else
    }
    if (found) return true;
    if (count == kBatch) continue;   // more may be waiting
    if (time_.now_us() - begin >= options_.reply_timeout_us) [[unlikely]] return false;
    time_.delay_us(options_.poll_us);
  }
}

bool AmdDisplayDpiaDmub::tps_notification(uint8_t instance, uint8_t tps) {
  uint8_t command[kDmubCommandBytes];
  const ByteView cmd(command, sizeof(command));
  return dmub_build_dpia_tps_notification(cmd, instance, tps) && dmub_.execute(ConstByteView(cmd)) == DmubStatus::Ok;
}

AmdDisplayStatus AmdDisplayDpiaDmub::query_hpd(uint8_t instance, bool* connected) {
  uint8_t command[kDmubCommandBytes];
  uint8_t reply[kDmubCommandBytes];
  const ByteView cmd(command, sizeof(command));
  if (!dmub_build_query_hpd_state(cmd, instance, DmubAuxChannel::Dpia)) [[unlikely]] return S::BadArgument;
  if (dmub_.execute(ConstByteView(cmd), ByteView(reply, sizeof(reply))) != DmubStatus::Ok) [[unlikely]] return S::Failed;
  DmubAuxResult result = DmubAuxResult::Unknown;
  if (!dmub_parse_query_hpd_state(ConstByteView(reply, sizeof(reply)), connected, &result) || result != DmubAuxResult::Success) [[unlikely]]
    return S::Failed;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDpiaDmub::dig_control(const AmdDpiaDigControl& control) {
  uint8_t command[kDmubCommandBytes];
  const ByteView cmd(command, sizeof(command));
  if (!dmub_build_dpia_dig_control(cmd, control)) [[unlikely]] return S::BadArgument;
  return dmub_.execute(ConstByteView(cmd)) == DmubStatus::Ok ? S::Ok : S::Failed;
}

AmdDisplayStatus AmdDisplayDpiaDmub::mst_alloc_slots(uint8_t instance, uint8_t slots, uint8_t* in_use) {
  uint8_t command[kDmubCommandBytes];
  uint8_t reply[kDmubCommandBytes];
  const ByteView cmd(command, sizeof(command));
  if (!dmub_build_dpia_mst_alloc_slots(cmd, instance, slots)) [[unlikely]] return S::BadArgument;
  if (dmub_.execute(ConstByteView(cmd), ByteView(reply, sizeof(reply))) != DmubStatus::Ok) [[unlikely]] return S::Failed;
  return dmub_parse_dpia_mst_alloc_slots(ConstByteView(reply, sizeof(reply)), in_use);
}

AmdDisplayStatus AmdDisplayDpiaDmub::hpd_int_enable(bool enable) {
  uint8_t command[kDmubCommandBytes];
  const ByteView cmd(command, sizeof(command));
  if (!dmub_build_dpia_hpd_int_enable(cmd, enable)) [[unlikely]] return S::BadArgument;
  return dmub_.execute(ConstByteView(cmd)) == DmubStatus::Ok ? S::Ok : S::Failed;
}

// ---------------------------------------------------------------------------------------------------------------- 7.1 AUX

AmdDisplayStatus AmdDisplayDpiaAux::transact(const DmubAuxAccess& access, DmubNotification* reply, bool* replied) {
  *replied = false;
  uint8_t command[kDmubCommandBytes];
  const ByteView cmd(command, sizeof(command));
  if (!dmub_build_dp_aux_access(cmd, access)) [[unlikely]] return S::BadArgument;
  if (dmub_.execute(ConstByteView(cmd)) != DmubStatus::Ok) [[unlikely]] return S::Failed;
  constexpr uint32_t kBatch = 8;
  uint8_t slots[kBatch * kDmubCommandBytes];
  const uint64_t begin = time_.now_us();
  for (;;) {
    uint32_t count = 0;
    if (dmub_.read_outbox1(ByteView(slots, sizeof(slots)), &count) != DmubStatus::Ok) [[unlikely]] return S::Failed;
    for (uint32_t i = 0; i < count; ++i) {
      const ConstByteView slot(slots + uint64_t(i) * kDmubCommandBytes, kDmubCommandBytes);
      DmubNotification n;
      if (!*replied && slot[0] == kDmubOutDpAuxReply && dmub_parse_notification(slot, &n) && n.instance == access.instance) {
        *reply = n;
        *replied = true;
        continue;
      }
      sink_.deliver(slot);
    }
    if (*replied) return S::Ok;
    if (count == kBatch) continue;
    if (time_.now_us() - begin >= reply_timeout_us_) return S::Ok;   // no reply: the caller counts it as a timeout
    time_.delay_us(kPollUs);
  }
}

AmdDisplayStatus AmdDisplayDpiaAux::with_retries(const DmubAuxAccess& access, DmubNotification* reply) {
  uint32_t defers = 0, invalids = 0, timeouts = 0;
  uint64_t first_defer = 0;
  for (uint32_t attempt = 0; attempt < kHardAttemptLimit; ++attempt) {
    bool replied = false;
    const S status = transact(access, reply, &replied);
    if (status != S::Ok) [[unlikely]] return status;
    const DmubAuxResult result = replied ? reply->result : DmubAuxResult::Timeout;
    switch (result) {
      case DmubAuxResult::Success:
        break;
      case DmubAuxResult::Timeout:
        if (++timeouts > kTimeoutRetries) return S::Timeout;
        continue;
      case DmubAuxResult::InvalidReply:
      case DmubAuxResult::ProtocolError:
        if (++invalids > kInvalidRetries) return S::Failed;
        time_.delay_us(kInvalidWaitUs);
        continue;
      default:   // a gone sink, an engine or firmware error
        return S::Failed;
    }
    switch (reply->reply_command) {
      case kAuxReplyAck:
        return S::Ok;
      case kAuxReplyDefer:
        if (defers++ == 0) first_defer = time_.now_us();
        if (defers >= kMinDefers && time_.now_us() - first_defer >= kDeferBudgetUs) return S::Timeout;
        time_.delay_us(kDeferWaitUs);
        continue;
      case kAuxReplyNack:
        return S::Failed;
      default:
        if (++invalids > kInvalidRetries) return S::Failed;
        time_.delay_us(kInvalidWaitUs);
        continue;
    }
  }
  return S::Timeout;
}

AmdDisplayStatus AmdDisplayDpiaAux::native(bool write, uint32_t address, ByteView read, ConstByteView data) {
  const uint64_t total = write ? data.size() : read.size();
  if (address > 0xFFFFF || total > 0x100000 - address) [[unlikely]] return S::BadArgument;
  uint64_t done = 0;
  uint32_t empty_replies = 0;
  while (done < total) {
    const uint32_t chunk = uint32_t(total - done < kAuxMaxPayload ? total - done : kAuxMaxPayload);
    DmubAuxAccess access;
    access.instance = dpia_;
    access.channel = DmubAuxChannel::Dpia;
    access.action = write ? kDmubAuxDpcdWrite : kDmubAuxDpcdRead;
    access.length = uint8_t(chunk);
    access.address = uint32_t(address + done);
    if (write) access.data = data.subview(done, chunk);
    DmubNotification reply;
    const S status = with_retries(access, &reply);
    if (status != S::Ok) [[unlikely]] return status;
    if (write) {
      done += chunk;
      continue;
    }
    // An ACK may carry fewer bytes than asked for: carry on from there. An ACK with none (or too many) is an invalid reply.
    const uint32_t got = reply.reply_length;
    if (got == 0 || got > chunk) [[unlikely]] {
      if (++empty_replies > kInvalidRetries) return S::Failed;
      continue;
    }
    if (!read.subview(done, got).copy_from(ConstByteView(reply.reply_data, got))) [[unlikely]] return S::Failed;
    done += got;
  }
  return S::Ok;
}

// ---------------------------------------------------------------------------------------------------------------- 7.3 training

struct AmdDisplayDpiaTrainer::Hop {
  uint32_t number;          // 0 the sink, 1.. a repeater; `repeaters_` is the DPIA
  uint32_t lanes;
  uint32_t cr_wait_us;
  uint32_t eq_wait_us;
  uint8_t eq_pattern;       // DPCD code: 2, 3 or 7
};

bool AmdDisplayDpiaTrainer::read_status(uint32_t hop, Status* status) {
  if (hop == 0) {
    uint8_t b[6] = {};   // 0x202..0x207 (0x205 the sink status)
    if (!aux_.dpcd_read(Dpcd::kLaneStatus, ByteView(b, 6))) [[unlikely]] return false;
    *status = {{b[0], b[1]}, b[2], {b[4], b[5]}};
    return true;
  }
  uint8_t b[5] = {};
  if (!aux_.dpcd_read(amd_display_lttpr_status_address(hop), ByteView(b, 5))) [[unlikely]] return false;
  *status = {{b[0], b[1]}, b[2], {b[3], b[4]}};
  return true;
}

bool AmdDisplayDpiaTrainer::send(uint8_t type, uint8_t data, AmdDpiaTrainingOutcome* outcome) {
  DmubSetConfigStatus status = DmubSetConfigStatus::Pending;
  const bool delivered = firmware_.set_config(instance_, type, data, &status);
  outcome->last_set_config = status;
  return delivered && status == DmubSetConfigStatus::Ack;
}

bool AmdDisplayDpiaTrainer::write_pattern(const Hop& hop, uint8_t pattern) {
  // Scrambling stays on for TPS4 only.
  const uint8_t value = uint8_t(pattern | (pattern == kPatternTps4 ? 0 : kScramblingDisable));
  if (!aux_.dpcd_write(amd_display_lttpr_pattern_address(hop.number), ConstByteView(&value, 1))) [[unlikely]] return false;
  // Non-transparent: the DPIA is told the pattern of every hop below it.
  if (non_transparent_ && hop.number < repeaters_ && !firmware_.tps_notification(instance_, pattern)) [[unlikely]] return false;
  return true;
}

bool AmdDisplayDpiaTrainer::write_lanes(const Hop& hop, const uint8_t* lane_set) {
  return aux_.dpcd_write(amd_display_lttpr_pattern_address(hop.number) + 1, ConstByteView(lane_set, hop.lanes));
}

AmdDisplayDpTrainingResult AmdDisplayDpiaTrainer::clock_recovery(const Hop& hop, uint8_t* lane_set, AmdDpiaTrainingOutcome* outcome) {
  outcome->cr_tries = 0;
  // The DPTX-to-DPIA hop: SET_LINK starts non-transparent training (and the clock sync packets); its acknowledgement is the CR.
  if (non_transparent_ && hop.number == repeaters_) {
    return send(kDpiaSetConfigSetLink, kDpiaSetLinkNonTransparent, outcome) ? Res::Success : Res::Abort;
  }
  const bool next_to_dpia = non_transparent_ && hop.number + 1 == repeaters_;
  uint32_t same = 0;
  Res result = Res::CrFailLane0;
  for (uint32_t tries = 0; same < kCrSameSwingLimit && tries < kCrMaxTries; ++tries) {
    if (tries == 0) {
      if (non_transparent_ && !send(kDpiaSetConfigSetTraining, kDpiaStageTps1, outcome)) [[unlikely]] return Res::Abort;
      if (!write_pattern(hop, Dpcd::kTrainingPattern1)) [[unlikely]] return Res::Abort;
    }
    // The DPIA drives only the hop right below it.
    if (next_to_dpia && !send(kDpiaSetConfigSetVspe, amd_dpia_vspe(lane_set[0]), outcome)) [[unlikely]] return Res::Abort;
    if (!write_lanes(hop, lane_set)) [[unlikely]] return Res::Abort;
    time_.delay_us(hop.cr_wait_us);
    Status status{};
    if (!read_status(hop.number, &status)) [[unlikely]] return Res::Abort;
    ++outcome->cr_tries;
    if (lanes_with(status.lane, hop.lanes, kLaneCrDone) == hop.lanes) return Res::Success;
    result = cr_failure(status.lane, hop.lanes);
    if (lane_set[0] & Dpcd::kTrainMaxSwingReached) break;
    const uint8_t requested = amd_display_dp_requested_drive(status.adjust, hop.lanes);
    constexpr uint8_t kDrive = Dpcd::kTrainVoltageMask | Dpcd::kTrainPreEmphasisMask;
    same = (requested & kDrive) == (lane_set[0] & kDrive) ? same + 1 : 0;
    for (uint32_t lane = 0; lane < hop.lanes; ++lane) lane_set[lane] = requested;
  }
  return result;
}

AmdDisplayDpTrainingResult AmdDisplayDpiaTrainer::equalisation(const Hop& hop, uint8_t* lane_set, AmdDpiaTrainingOutcome* outcome) {
  outcome->eq_tries = 0;
  if (non_transparent_ && hop.number == repeaters_) return Res::Success;   // the DPTX-to-DPIA hop needs no EQ
  const bool next_to_dpia = non_transparent_ && hop.number + 1 == repeaters_;
  for (uint32_t tries = 0; tries < kEqMaxTries; ++tries) {
    if (tries == 0) {
      if (non_transparent_ && !send(kDpiaSetConfigSetTraining, hop.eq_pattern, outcome)) [[unlikely]] return Res::Abort;
      if (!write_pattern(hop, hop.eq_pattern)) [[unlikely]] return Res::Abort;
    }
    if (next_to_dpia && !send(kDpiaSetConfigSetVspe, amd_dpia_vspe(lane_set[0]), outcome)) [[unlikely]] return Res::Abort;
    if (!write_lanes(hop, lane_set)) [[unlikely]] return Res::Abort;
    // The second sink iteration waits for the clock sync packets.
    uint32_t wait = hop.eq_wait_us;
    if (non_transparent_ && hop.number == 0 && tries == 1 && wait < kClockSyncUs) wait = kClockSyncUs;
    time_.delay_us(wait);
    Status status{};
    if (!read_status(hop.number, &status)) [[unlikely]] return Res::Abort;
    ++outcome->eq_tries;
    const uint32_t cr = lanes_with(status.lane, hop.lanes, kLaneCrDone);
    if (cr == 0) return Res::EqFailCr;
    if (cr < hop.lanes) return Res::EqFailCrPartial;
    if (lanes_with(status.lane, hop.lanes, kLaneCrDone | kLaneEqDone | kLaneSymbolLocked) == hop.lanes && (status.align & kInterlaneAlignDone))
      return Res::Success;
    const uint8_t requested = amd_display_dp_requested_drive(status.adjust, hop.lanes);
    for (uint32_t lane = 0; lane < hop.lanes; ++lane) lane_set[lane] = requested;
  }
  return Res::EqFailEq;
}

AmdDisplayDpTrainingResult AmdDisplayDpiaTrainer::end_hop(const Hop& hop, AmdDisplayDpTrainingResult result, AmdDpiaTrainingOutcome* outcome) {
  const uint8_t off = Dpcd::kTrainingPatternDisable;
  if (non_transparent_ && hop.number == repeaters_) {
    // No DPCD pattern on the DPTX-to-DPIA hop: the DPIA is told it is done.
    if (!send(kDpiaSetConfigSetTraining, kDpiaStageUfpDone, outcome)) [[unlikely]] return Res::Abort;
  } else if (!aux_.dpcd_write(amd_display_lttpr_pattern_address(hop.number), ConstByteView(&off, 1))) [[unlikely]] {
    return Res::Abort;
  }
  if (non_transparent_ && hop.number == 0 && !send(kDpiaSetConfigSetTraining, kDpiaStageDprxDone, outcome)) [[unlikely]] return Res::Abort;
  return result;
}

void AmdDisplayDpiaTrainer::abort_hop(uint32_t hop, bool consolidated, AmdDpiaTrainingOutcome* outcome) {
  // Best effort: the sink may be gone.
  const uint8_t zero = 0;
  (void)aux_.dpcd_write(amd_display_lttpr_pattern_address(hop), ConstByteView(&zero, 1));
  (void)aux_.dpcd_write(Dpcd::kLinkBwSet, ConstByteView(&zero, 1));
  (void)aux_.dpcd_write(Dpcd::kLaneCountSet, ConstByteView(&zero, 1));
  if (!consolidated) (void)send(kDpiaSetConfigSetLink, 0, outcome);
}

AmdDisplayStatus AmdDisplayDpiaTrainer::train(const AmdDisplayDpLinkSetting& setting, const AmdDpiaTrainingOptions& options, AmdDpiaTrainingOutcome* outcome) {
  using Mode = AmdDpiaLttprMode;
  if (amd_display_dp_is_uhbr(setting.rate_10mbps) || !amd_display_dp_setting_valid(setting) || options.repeaters > kLttprMaxRepeaters) [[unlikely]]
    return S::BadArgument;
  if (options.mode == Mode::NonTransparent && options.repeaters == 0) [[unlikely]] return S::BadArgument;
  *outcome = AmdDpiaTrainingOutcome{};
  instance_ = options.instance;
  non_transparent_ = options.mode == Mode::NonTransparent;
  repeaters_ = non_transparent_ ? options.repeaters : 0;
  const uint32_t lanes = setting.lanes;
  outcome->failed_hop = repeaters_;

  // Step 1: the receiver capabilities, channel coding, LTTPR mode, link settings and FEC ready.
  uint8_t caps[Dpcd::kReceiverBytes] = {};
  if (!aux_.dpcd_read(0, ByteView(caps, Dpcd::kReceiverBytes))) [[unlikely]] return S::Ok;
  const uint8_t coding = kCoding8b10b;
  if (!aux_.dpcd_write(kChannelCodingSet, ConstByteView(&coding, 1))) [[unlikely]] return S::Ok;
  if (options.mode != Mode::None && options.repeaters > 0) {
    const AmdDisplayLttprMode mode = non_transparent_ ? AmdDisplayLttprMode::NonTransparent : AmdDisplayLttprMode::Transparent;
    if (amd_display_lttpr_set_mode(aux_, mode) != S::Ok) [[unlikely]] return S::Ok;
  }
  const uint8_t link[2] = {amd_display_dp_rate_code(setting.rate_10mbps), uint8_t(lanes | ((caps[2] & kCapEnhancedFraming) ? kEnhancedFraming : 0))};
  const uint8_t spread = uint8_t(options.downspread && (caps[3] & kCapDownspread) ? kDownspread05 : 0);
  // From the link settings on, a failure is an abort with the step 4 clean-up (LINK_BW_SET may already hold the rate).
  if (!aux_.dpcd_write(Dpcd::kLinkBwSet, ConstByteView(link, 2)) || !aux_.dpcd_write(Dpcd::kDownspreadCtrl, ConstByteView(&spread, 1))) [[unlikely]] {
    abort_hop(repeaters_, options.consolidated_training, outcome);
    return S::Ok;
  }
  if (options.fec_ready) {
    const uint8_t fec = kFecReady;
    if (!aux_.dpcd_write(kFecConfiguration, ConstByteView(&fec, 1))) [[unlikely]] {
      abort_hop(repeaters_, options.consolidated_training, outcome);
      return S::Ok;
    }
  }

  // The sink's intervals and EQ pattern.
  const uint8_t interval_byte = caps[0] >= kRevision12 ? caps[Dpcd::kTrainingAuxRdInterval] : 0;
  const uint32_t field_us = uint32_t(interval_byte & kIntervalMask) * kIntervalUnitUs;
  uint32_t transparent_cr = kCrDefaultUs;
  if (interval_byte != 0) transparent_cr = field_us != 0 ? field_us : kCrWithByteUs;
  const uint32_t sink_eq = field_us != 0 ? field_us : kEqDefaultUs;
  uint8_t sink_pattern = Dpcd::kTrainingPattern2;
  if (caps[3] & kCapTps4) sink_pattern = kPatternTps4;
  else if (caps[2] & kCapTps3) sink_pattern = Dpcd::kTrainingPattern3;
  outcome->eq_pattern = sink_pattern;

  // Step 2 (non-transparent: from the DPIA down to the sink) or step 3 (the sink only).
  uint8_t lane_set[4] = {};
  Res result = Res::Success;
  uint32_t number = repeaters_;
  for (;; --number) {
    Hop hop{number, lanes, non_transparent_ ? kCrWaitUs : transparent_cr, sink_eq, sink_pattern};
    outcome->failed_hop = number;
    if (number != 0 && number != repeaters_) {
      // A repeater below the DPIA: TPS4 and its own EQ interval.
      uint8_t raw = 0;
      if (!aux_.dpcd_read(amd_display_lttpr_interval_address(number), ByteView(&raw, 1))) [[unlikely]] {
        result = Res::Abort;
        break;
      }
      hop.eq_wait_us = amd_display_lttpr_eq_interval_us(raw);
      hop.eq_pattern = kPatternTps4;
    }
    for (uint8_t& lane : lane_set) lane = 0;
    result = clock_recovery(hop, lane_set, outcome);
    if (result == Res::Success) result = equalisation(hop, lane_set, outcome);
    if (result != Res::Success) {
      // A conventional failure ends the hop (the fallback may try again); an abort is cleaned up below.
      if (result != Res::Abort) result = end_hop(hop, result, outcome);
      break;
    }
    result = end_hop(hop, Res::Success, outcome);
    if (result != Res::Success) break;
    ++outcome->hops_trained;
    if (number == 0) break;
  }
  for (uint32_t lane = 0; lane < 4; ++lane) outcome->lane_set[lane] = lane_set[lane];

  // Step 4.
  if (result == Res::Success) {
    time_.delay_us(kLinkCheckDelayUs);
    Status status{};
    if (!read_status(0, &status)) [[unlikely]] {
      result = Res::Abort;
      abort_hop(0, options.consolidated_training, outcome);
    } else if (lanes_with(status.lane, lanes, kLaneCrDone | kLaneEqDone | kLaneSymbolLocked) != lanes || !(status.align & kInterlaneAlignDone)) {
      outcome->link_lost = true;
      result = Res::EqFailEq;
    }
  } else if (result == Res::Abort) {
    abort_hop(number, options.consolidated_training, outcome);
  }
  outcome->result = result;
  return S::Ok;
}

}  // namespace hardware::amd_display
