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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMsgBus.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr uint8_t kPortA = 0, kPortB = 1, kPortTc1 = 3, kPortTc4 = 6;

// 6.3: the Type-C formula, 0x16F240 + 0x200 x (idx - 3) + 4 x lane (A/B use idx 7/8 from version 20); `base` is the A/B (version 14)
// register of port A, `tc_base` the one of TC1.
uint32_t lane_register(uint8_t version, uint8_t port, uint8_t lane, uint32_t base, uint32_t tc_base) {
  if (lane > 1) [[unlikely]] return kNone;
  uint32_t index;
  if (port == kPortA || port == kPortB) {
    if (version < 20) return base + 0x100u * port + 4u * lane;
    index = port + 7u;
  } else if (port >= kPortTc1 && port <= kPortTc4) {
    index = port;
  } else [[unlikely]] {
    return kNone;
  }
  return tc_base + 0x200u * (index - 3u) + 4u * lane;
}

uint32_t command(uint32_t type) { return type << IntelDisplaySklMsgBus::kCommandShift; }
uint32_t response_type(uint32_t status) { return (status >> IntelDisplaySklMsgBus::kCommandShift) & 0xFu; }

}  // namespace

const char* msgbus_status_name(MsgBusStatus status) {
  switch (status) {
    case MsgBusStatus::Ok: return "ok";
    case MsgBusStatus::InvalidPort: return "no message bus for this port";
    case MsgBusStatus::PendingTimeout: return "transaction pending timed out";
    case MsgBusStatus::NoResponse: return "PHY did not respond";
    case MsgBusStatus::ResponseTimeout: return "response timed out";
    case MsgBusStatus::ErrorResponse: return "PHY reported an error";
    case MsgBusStatus::UnexpectedResponse: return "unexpected response type";
    case MsgBusStatus::ResetTimeout: return "bus reset timed out";
    case MsgBusStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

uint32_t IntelDisplaySklMsgBus::control_offset(uint8_t version, uint8_t port, uint8_t lane) {
  return lane_register(version, port, lane, 0x64040, 0x16F240);
}
uint32_t IntelDisplaySklMsgBus::status_offset(uint8_t version, uint8_t port, uint8_t lane) {
  const uint32_t control = control_offset(version, port, lane);
  return control == kNone ? kNone : control + 8u;
}
uint32_t IntelDisplaySklMsgBus::timer_offset(uint8_t version, uint8_t port, uint8_t lane) {
  return lane_register(version, port, lane, 0x640D8, 0x16F258);
}
uint32_t IntelDisplaySklMsgBus::p2p_status_offset(uint8_t version, uint8_t port, uint8_t lane) {
  if (version < 35) [[unlikely]] return kNone;
  const uint32_t control = control_offset(version, port, lane);
  return control == kNone ? kNone : control + 0x60u;
}

bool IntelDisplaySklMsgBus::lane_of(uint8_t port, uint8_t lane, Lane* out) const {
  if (version_ < 14) [[unlikely]] return false;
  out->control = control_offset(version_, port, lane);
  out->timer = timer_offset(version_, port, lane);
  if (out->control == kNone || out->timer == kNone) [[unlikely]] return false;
  if (out->control + 8u > r_.length() || out->timer + 4u > r_.length()) [[unlikely]] return false;
  out->status = out->control + 8u;
  out->p2p_status = p2p_status_offset(version_, port, lane);
  return true;
}

MsgBusStatus IntelDisplaySklMsgBus::reset_locked(const Lane& l) {
  r_.write32(l.control, kTransactionReset);
  uint32_t last = 0;
  if (!r_.poll32(l.control, kTransactionReset, 0, time_, kTimeoutUs, 10, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? MsgBusStatus::DeviceNotAnswering : MsgBusStatus::ResetTimeout;
  }
  clear_response(l);
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::bus_reset(uint8_t port, uint8_t lane) {
  Lane l;
  if (!lane_of(port, lane, &l)) [[unlikely]] return MsgBusStatus::InvalidPort;
  kernel::ScopedMutex hold(mutex_);
  return reset_locked(l);
}

MsgBusStatus IntelDisplaySklMsgBus::init_timers(uint8_t port, uint8_t lane_mask) {
  if ((lane_mask & kCx0BothLanes) == 0 || (lane_mask & ~kCx0BothLanes) != 0) [[unlikely]] return MsgBusStatus::InvalidPort;
  kernel::ScopedMutex hold(mutex_);
  for (uint8_t lane = 0; lane < 2; ++lane) {
    if (!(lane_mask & (1u << lane))) continue;
    Lane l;
    if (!lane_of(port, lane, &l)) [[unlikely]] return MsgBusStatus::InvalidPort;
    r_.update32(l.timer, kTimerValueMask, kTimerValue);
  }
  return MsgBusStatus::Ok;
}

// Step 4: RESPONSE_READY within 1 ms, then the error bit and the response type. On any failure the bus is reset.
MsgBusStatus IntelDisplaySklMsgBus::wait_response(const Lane& l, uint32_t expected, uint32_t* status) {
  uint32_t last = 0;
  if (!r_.poll32(l.status, kResponseReady, kResponseReady, time_, kTimeoutUs, 10, &last)) [[unlikely]] {
    const uint32_t timer = r_.read32(l.timer);
    (void)reset_locked(l);
    return (timer & kTimerTimedOut) ? MsgBusStatus::ResponseTimeout : MsgBusStatus::NoResponse;
  }
  *status = last;
  if (last == 0xFFFFFFFFu) [[unlikely]] return MsgBusStatus::DeviceNotAnswering;
  if (last & kErrorSet) [[unlikely]] {
    (void)reset_locked(l);
    return MsgBusStatus::ErrorResponse;
  }
  if (response_type(last) != expected) [[unlikely]] {
    (void)reset_locked(l);
    return MsgBusStatus::UnexpectedResponse;
  }
  return MsgBusStatus::Ok;
}

// Steps 1-2: the previous transaction is over, the response flags are clear.
static MsgBusStatus begin(driver::IRegisterSpace& r, driver::ITimeSource& time, uint32_t control, uint32_t busy_bit, uint32_t status) {
  uint32_t last = 0;
  if (!r.poll32(control, busy_bit, 0, time, IntelDisplaySklMsgBus::kTimeoutUs, 10, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? MsgBusStatus::DeviceNotAnswering : MsgBusStatus::PendingTimeout;
  }
  r.write32(status, IntelDisplaySklMsgBus::kResponseReady | IntelDisplaySklMsgBus::kErrorSet);
  return MsgBusStatus::Ok;
}

// Steps 5-6 after a successful transaction: clear the flags; below version 30 reset the bus every time (workaround).
MsgBusStatus IntelDisplaySklMsgBus::finish(const Lane& l, MsgBusStatus status) {
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  clear_response(l);
  if (version_ < 30) return reset_locked(l);
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::read_once(const Lane& l, uint16_t address, uint8_t* value) {
  MsgBusStatus status = begin(r_, time_, l.control, kPending, l.status);
  if (status == MsgBusStatus::PendingTimeout) [[unlikely]] {
    (void)reset_locked(l);
    return status;
  }
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  r_.write32(l.control, kPending | command(kCommandRead) | (address & kPhyAddressMask));
  uint32_t response = 0;
  status = wait_response(l, kResponseReadAck, &response);
  if (status == MsgBusStatus::Ok) *value = uint8_t(response >> 16);
  return finish(l, status);
}

MsgBusStatus IntelDisplaySklMsgBus::write_once(const Lane& l, uint16_t address, uint8_t value, bool committed) {
  MsgBusStatus status = begin(r_, time_, l.control, kPending, l.status);
  if (status == MsgBusStatus::PendingTimeout) [[unlikely]] {
    (void)reset_locked(l);
    return status;
  }
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  r_.write32(l.control, kPending | command(committed ? kCommandWriteCommitted : kCommandWriteUncommitted) | (uint32_t{value} << 16) |
                            (address & kPhyAddressMask));
  uint32_t last = 0;
  if (!r_.poll32(l.control, kPending, 0, time_, kTimeoutUs, 10, &last)) [[unlikely]] {
    if (last == 0xFFFFFFFFu) return MsgBusStatus::DeviceNotAnswering;
    (void)reset_locked(l);
    return MsgBusStatus::PendingTimeout;
  }
  if (committed) {
    uint32_t response = 0;
    status = wait_response(l, kResponseWriteAck, &response);
  } else if (r_.read32(l.status) & kErrorSet) [[unlikely]] {
    (void)reset_locked(l);
    status = MsgBusStatus::ErrorResponse;
  }
  return finish(l, status);
}

MsgBusStatus IntelDisplaySklMsgBus::read_locked(const Lane& l, uint16_t address, uint8_t* value) {
  MsgBusStatus status = MsgBusStatus::Ok;
  for (uint32_t attempt = 0; attempt < kTries; ++attempt) {
    status = read_once(l, address, value);
    if (status == MsgBusStatus::Ok) return status;
    if (status == MsgBusStatus::DeviceNotAnswering) [[unlikely]] return status;
  }
  return status;
}

MsgBusStatus IntelDisplaySklMsgBus::write_locked(const Lane& l, uint16_t address, uint8_t value, bool committed) {
  MsgBusStatus status = MsgBusStatus::Ok;
  for (uint32_t attempt = 0; attempt < kTries; ++attempt) {
    status = write_once(l, address, value, committed);
    if (status == MsgBusStatus::Ok) return status;
    if (status == MsgBusStatus::DeviceNotAnswering) [[unlikely]] return status;
  }
  return status;
}

bool IntelDisplaySklMsgBus::lanes_of(uint8_t port, uint8_t lane_mask, uint16_t address, Lane (&lanes)[2]) const {
  if ((lane_mask & kCx0BothLanes) == 0 || (lane_mask & ~kCx0BothLanes) != 0 || address > kPhyAddressMask) [[unlikely]] return false;
  for (uint8_t lane = 0; lane < 2; ++lane) {
    if ((lane_mask & (1u << lane)) && !lane_of(port, lane, &lanes[lane])) [[unlikely]] return false;
  }
  return true;
}

MsgBusStatus IntelDisplaySklMsgBus::write_lanes_locked(const Lane (&lanes)[2], uint8_t lane_mask, uint16_t address, uint8_t value, bool committed) {
  for (uint8_t lane = 0; lane < 2; ++lane) {
    if (!(lane_mask & (1u << lane))) continue;
    const MsgBusStatus status = write_locked(lanes[lane], address, value, committed);
    if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  }
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::rmw_lanes_locked(const Lane (&lanes)[2], uint8_t lane_mask, uint16_t address, uint8_t clear, uint8_t set, bool committed) {
  for (uint8_t lane = 0; lane < 2; ++lane) {
    if (!(lane_mask & (1u << lane))) continue;
    uint8_t old = 0;
    MsgBusStatus status = read_locked(lanes[lane], address, &old);
    if (status != MsgBusStatus::Ok) [[unlikely]] return status;
    const uint8_t updated = uint8_t((old & ~clear) | set);
    if (updated == old) continue;
    status = write_locked(lanes[lane], address, updated, committed);
    if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  }
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::read(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t* value) {
  Lane lanes[2];
  if (!lanes_of(port, lane_mask, address, lanes)) [[unlikely]] return MsgBusStatus::InvalidPort;
  kernel::ScopedMutex hold(mutex_);
  return read_locked(lanes[(lane_mask & kCx0Lane0) ? 0 : 1], address, value);
}

MsgBusStatus IntelDisplaySklMsgBus::write(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t value, bool committed) {
  Lane lanes[2];
  if (!lanes_of(port, lane_mask, address, lanes)) [[unlikely]] return MsgBusStatus::InvalidPort;
  kernel::ScopedMutex hold(mutex_);
  return write_lanes_locked(lanes, lane_mask, address, value, committed);
}

MsgBusStatus IntelDisplaySklMsgBus::rmw(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t clear, uint8_t set, bool committed) {
  Lane lanes[2];
  if (!lanes_of(port, lane_mask, address, lanes)) [[unlikely]] return MsgBusStatus::InvalidPort;
  kernel::ScopedMutex hold(mutex_);
  return rmw_lanes_locked(lanes, lane_mask, address, clear, set, committed);
}

// 12.6.6: P2P pending clear, flags cleared, the write with P2P pending, the write acknowledge, 150 µs, flags cleared again.
MsgBusStatus IntelDisplaySklMsgBus::p2p_once(const Lane& l, uint16_t address, uint8_t value) {
  MsgBusStatus status = begin(r_, time_, l.control, kP2pPending, l.status);
  if (status == MsgBusStatus::PendingTimeout) [[unlikely]] {
    (void)reset_locked(l);
    return status;
  }
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  r_.write32(l.control, kP2pPending | command(kCommandWriteCommitted) | (uint32_t{value} << 16) | (address & kPhyAddressMask));
  uint32_t last = 0;
  if (!r_.poll32(l.status, kResponseReady, kResponseReady, time_, kTimeoutUs, 10, &last)) [[unlikely]] {
    const uint32_t timer = r_.read32(l.timer);
    (void)reset_locked(l);
    return (timer & kTimerTimedOut) ? MsgBusStatus::ResponseTimeout : MsgBusStatus::NoResponse;
  }
  if (last == 0xFFFFFFFFu) [[unlikely]] return MsgBusStatus::DeviceNotAnswering;
  if (last & kErrorSet) [[unlikely]] {
    r_.write32(l.p2p_status, kResponseReady);
    (void)reset_locked(l);
    return MsgBusStatus::ErrorResponse;
  }
  if (response_type(last) != kResponseWriteAck) [[unlikely]] {
    (void)reset_locked(l);
    return MsgBusStatus::UnexpectedResponse;
  }
  time_.delay_us(kP2pSettleUs);
  clear_response(l);
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::p2p_write(uint8_t port, uint8_t lane_mask, uint16_t address, uint8_t value) {
  Lane lanes[2];
  if (version_ < 35 || !lanes_of(port, lane_mask, address, lanes)) [[unlikely]] return MsgBusStatus::InvalidPort;
  kernel::ScopedMutex hold(mutex_);
  for (uint8_t lane = 0; lane < 2; ++lane) {
    if (!(lane_mask & (1u << lane))) continue;
    MsgBusStatus status = MsgBusStatus::Ok;
    for (uint32_t attempt = 0; attempt < kTries; ++attempt) {
      status = p2p_once(lanes[lane], address, value);
      if (status == MsgBusStatus::Ok || status == MsgBusStatus::DeviceNotAnswering) break;
    }
    if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  }
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::c20_sram_write(uint8_t port, uint8_t lane_mask, uint16_t address, uint16_t value) {
  Lane lanes[2];
  if (!lanes_of(port, lane_mask, kC20WrDataL, lanes)) [[unlikely]] return MsgBusStatus::InvalidPort;
  struct Step {
    uint16_t phy;
    uint8_t byte;
    bool committed;
  };
  const Step steps[4] = {{kC20WrAddressH, uint8_t(address >> 8), false},
                         {kC20WrAddressL, uint8_t(address), false},
                         {kC20WrDataH, uint8_t(value >> 8), false},
                         {kC20WrDataL, uint8_t(value), true}};
  // The four writes of one word stay together: another thread's SRAM access in between would change the address.
  kernel::ScopedMutex hold(mutex_);
  for (const Step& step : steps) {
    const MsgBusStatus status = write_lanes_locked(lanes, lane_mask, step.phy, step.byte, step.committed);
    if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  }
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::c20_sram_read(uint8_t port, uint8_t lane_mask, uint16_t address, uint16_t* value) {
  Lane lanes[2];
  if (!lanes_of(port, lane_mask, kC20RdDataH, lanes)) [[unlikely]] return MsgBusStatus::InvalidPort;
  // The address goes to the lane that is read (the first of the mask).
  const uint8_t index = (lane_mask & kCx0Lane0) ? 0 : 1;
  const Lane& l = lanes[index];
  kernel::ScopedMutex hold(mutex_);
  MsgBusStatus status = write_locked(l, kC20RdAddressH, uint8_t(address >> 8), false);
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  status = write_locked(l, kC20RdAddressL, uint8_t(address), true);
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  uint8_t high = 0, low = 0;
  status = read_locked(l, kC20RdDataH, &high);
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  status = read_locked(l, kC20RdDataL, &low);
  if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  *value = uint16_t(uint16_t{high} << 8 | low);
  return MsgBusStatus::Ok;
}

MsgBusStatus IntelDisplaySklMsgBus::c10_vdr_begin(uint8_t port, uint8_t lane_mask) {
  return rmw(port, lane_mask, kC10VdrControl1, 0, kC10VdrMsgbusAccess, true);
}

MsgBusStatus IntelDisplaySklMsgBus::c10_vdr_commit(uint8_t port, uint8_t lane_mask, bool master_lane_pll) {
  Lane lanes[2];
  if (!lanes_of(port, lane_mask, kC10VdrControl1, lanes)) [[unlikely]] return MsgBusStatus::InvalidPort;
  kernel::ScopedMutex hold(mutex_);
  // MASTER_LANE goes with UPDATE_CFG on lane 0 only, when the PLL is being committed.
  for (uint8_t lane = 0; lane < 2; ++lane) {
    const uint8_t bit = uint8_t(1u << lane);
    if (!(lane_mask & bit)) continue;
    const uint8_t set = uint8_t(kC10VdrUpdateCfg | (master_lane_pll && lane == 0 ? kC10VdrMasterLane : 0));
    const MsgBusStatus status = rmw_lanes_locked(lanes, bit, kC10VdrControl1, 0, set, true);
    if (status != MsgBusStatus::Ok) [[unlikely]] return status;
  }
  return MsgBusStatus::Ok;
}

}  // namespace hardware::intel_display_skl
