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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"

namespace hardware::amd_fw {

const char* smu_status_name(SmuStatus status) {
  switch (status) {
    case SmuStatus::Ok: return "ok";
    case SmuStatus::Timeout: return "timeout";
    case SmuStatus::Failed: return "command failed";
    case SmuStatus::NotSupported: return "not supported";
    case SmuStatus::InvalidArgument: return "prerequisites not met";
    case SmuStatus::Busy: return "busy";
    case SmuStatus::Hung: return "firmware hung";
    case SmuStatus::DeviceGone: return "device gone";
    case SmuStatus::Dropped: return "not sent";
  }
  return "?";
}

SmuStatus decode_swsmu_response(uint32_t response) {
  switch (response) {
    case 0x00: return SmuStatus::Timeout;
    case 0x01: return SmuStatus::Ok;
    case 0xFF: return SmuStatus::Failed;
    case 0xFE: return SmuStatus::NotSupported;
    case 0xFD: return SmuStatus::InvalidArgument;
    case 0xFC: return SmuStatus::Busy;
    default: return SmuStatus::Hung;   // 0xFB (debug end), 0xFFFFFFFF (maybe a bus error) and anything undefined
  }
}

bool resolve_mailbox(IAmdFwDevice& device, const MailboxLayout& layout, ResolvedMailbox* out) {
  if (layout.argument_count > 4) [[unlikely]] return false;
  ResolvedMailbox m;
  m.argument_count = layout.argument_count;
  const auto one = [&](uint32_t offset, uint64_t* bytes) {
    if (layout.absolute) {
      const uint64_t b = uint64_t{offset} * 4;
      if (b > device.registers().length() || device.registers().length() - b < 4) [[unlikely]] return false;
      *bytes = b;
      return true;
    }
    return register_offset(device, RegisterName{Ip::Mp1, layout.segment, offset}, bytes);
  };
  if (!one(layout.message, &m.message) || !one(layout.response, &m.response)) [[unlikely]] return false;
  for (uint8_t i = 0; i < layout.argument_count; ++i) {
    if (!one(layout.arguments[i], &m.arguments[i])) [[unlikely]] return false;
  }
  *out = m;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ swsmu

SwsmuMailbox::SwsmuMailbox(driver::IRegisterSpace& registers, driver::ITimeSource& time, const ResolvedMailbox& mailbox,
                           const swsmu::BackendMap& map, uint64_t polls)
    : registers_(registers), time_(time), mailbox_(mailbox), map_(map), polls_(polls) {}

void SwsmuMailbox::firmware_reloaded() {
  kernel::ScopedMutex guard(mutex_);
  initial_ = true;
  hung_ = false;
}

bool SwsmuMailbox::wait_response(uint32_t* response) {
  // Polls of 1 us: the time source measures the budget, so a preempted thread still gets its full count of microseconds.
  return registers_.poll(time_, polls_, 1, [&] {
    *response = registers_.read32(mailbox_.response);
    return *response != 0;
  });
}

SmuStatus SwsmuMailbox::send(swsmu::Message message, uint32_t argument, uint32_t* output) {
  Options options;
  options.outputs = output;
  options.output_count = output ? 1 : 0;
  return send(message, ArrayView<const uint32_t>(&argument, 1), options);
}

SmuStatus SwsmuMailbox::send(swsmu::Message message, ArrayView<const uint32_t> arguments, const Options& options) {
  kernel::ScopedMutex guard(mutex_);
  return send_locked(message, arguments, options);
}

SmuStatus SwsmuMailbox::send_locked(swsmu::Message message, ArrayView<const uint32_t> arguments, const Options& options) {
  const uint32_t index = static_cast<uint32_t>(message);
  if (index >= swsmu::kMessageCount) [[unlikely]] return SmuStatus::NotSupported;
  const swsmu::MessageSlot slot = map_.messages[index];
  // A message this chip does not have, or whose number the document leaves open, is never sent.
  if (slot.number == swsmu::kAbsent || slot.number == swsmu::kUnknown) [[unlikely]] return SmuStatus::NotSupported;
  if (arguments.size() > mailbox_.argument_count || options.output_count > mailbox_.argument_count) [[unlikely]]
    return SmuStatus::InvalidArgument;
  // Messages not marked as VF-allowed are dropped on a VF (6.5).
  if (vf_ && !(slot.flags & swsmu::kFlagVf)) return SmuStatus::Dropped;
  const bool ras_priority = (slot.flags & swsmu::kFlagRasPriority) != 0;
  if (ras_fatal_ && !ras_priority) [[unlikely]] return SmuStatus::Dropped;
  if (hung_) [[unlikely]] return SmuStatus::Hung;

  // 1. Pre-poll, unless this is the first message after a load or the message needs no pre-check; a RAS-priority message after a fatal error
  // skips it when the register reads 0.
  bool pre_poll = !initial_ && !(slot.flags & swsmu::kFlagNoPrecheck);
  if (pre_poll && ras_fatal_ && registers_.read32(mailbox_.response) == 0) pre_poll = false;
  if (pre_poll) {
    uint32_t response = 0;
    if (!wait_response(&response)) [[unlikely]] return SmuStatus::Timeout;
    if (decode_swsmu_response(response) == SmuStatus::Hung) [[unlikely]] {
      hung_ = true;
      return SmuStatus::Hung;
    }
  }
  // 2. to 4.
  registers_.write32(mailbox_.response, 0);
  for (uint8_t i = 0; i < mailbox_.argument_count; ++i) registers_.write32(mailbox_.arguments[i], i < arguments.size() ? arguments[i] : 0);
  registers_.write32(mailbox_.message, slot.number);
  initial_ = false;
  if (options.async) return SmuStatus::Ok;
  // 5. and 6.
  uint32_t response = 0;
  if (!wait_response(&response)) [[unlikely]] return SmuStatus::Timeout;
  const SmuStatus status = decode_swsmu_response(response);
  if (status == SmuStatus::Hung) [[unlikely]] {
    hung_ = true;
    return status;
  }
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  // 7.
  for (uint8_t i = 0; i < options.output_count; ++i) options.outputs[i] = registers_.read32(mailbox_.arguments[i]);
  return SmuStatus::Ok;
}

namespace {
bool map_has(const swsmu::BackendMap& map, swsmu::Message message) {
  const uint16_t number = map.messages[static_cast<uint32_t>(message)].number;
  return number != swsmu::kAbsent && number != swsmu::kUnknown;
}
}  // namespace

SmuStatus SwsmuMailbox::set_address(swsmu::Message high_message, swsmu::Message low_message, swsmu::Message single, uint64_t gpu_address) {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t high = static_cast<uint32_t>(gpu_address >> 32), low = static_cast<uint32_t>(gpu_address);
  // MP1 15: one message with argument 0 = low and argument 1 = high (status file) where the back end has no High/Low pair.
  if (!map_has(map_, high_message) && map_has(map_, single)) {
    const uint32_t both[2] = {low, high};
    return send_locked(single, ArrayView<const uint32_t>(both), {});
  }
  SmuStatus status = send_locked(high_message, ArrayView<const uint32_t>(&high, 1), {});
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send_locked(low_message, ArrayView<const uint32_t>(&low, 1), {});
}

SmuStatus SwsmuMailbox::set_driver_table(uint64_t gpu_address) {
  return set_address(swsmu::Message::SetDriverDramAddrHigh, swsmu::Message::SetDriverDramAddrLow, swsmu::Message::SetDriverDramAddr,
                     gpu_address);
}

SmuStatus SwsmuMailbox::set_tool_table(uint64_t gpu_address) {
  return set_address(swsmu::Message::SetToolsDramAddrHigh, swsmu::Message::SetToolsDramAddrLow, swsmu::Message::SetToolsDramAddr,
                     gpu_address);
}

SmuStatus SwsmuMailbox::table_argument(swsmu::Table table, uint16_t sub, uint32_t* out) const {
  const uint32_t index = static_cast<uint32_t>(table);
  if (index >= swsmu::kTableCount) [[unlikely]] return SmuStatus::NotSupported;
  const swsmu::TableSlot slot = map_.tables[index];
  if (slot.number == swsmu::kAbsent || slot.number == swsmu::kUnknown || !slot.transferable) [[unlikely]] return SmuStatus::NotSupported;
  *out = (uint32_t{sub} << 16) | slot.number;
  return SmuStatus::Ok;
}

SmuStatus SwsmuMailbox::table_to_smu(IAmdFwDevice& device, ByteView driver_table, swsmu::Table table, uint16_t sub, ConstByteView source) {
  uint32_t argument = 0;
  const SmuStatus status = table_argument(table, sub, &argument);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  kernel::ScopedMutex guard(mutex_);   // the driver table is one buffer for every table: the lock keeps the copy and the message together
  ByteView target;
  if (!driver_table.try_subview(0, source.size(), &target) || !target.copy_from(source)) [[unlikely]] return SmuStatus::InvalidArgument;
  device.hdp_flush();
  return send_locked(swsmu::Message::TransferTableDram2Smu, ArrayView<const uint32_t>(&argument, 1), {});
}

SmuStatus SwsmuMailbox::table_from_smu(IAmdFwDevice& device, ConstByteView driver_table, swsmu::Table table, uint16_t sub, ByteView destination) {
  uint32_t argument = 0;
  SmuStatus status = table_argument(table, sub, &argument);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  kernel::ScopedMutex guard(mutex_);
  ConstByteView from;
  if (!driver_table.try_subview(0, destination.size(), &from)) [[unlikely]] return SmuStatus::InvalidArgument;
  status = send_locked(swsmu::Message::TransferTableSmu2Dram, ArrayView<const uint32_t>(&argument, 1), {});
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  device.hdp_invalidate();
  if (!destination.copy_from(from)) [[unlikely]] return SmuStatus::InvalidArgument;
  return SmuStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ older mailboxes

LegacyMailbox::LegacyMailbox(driver::IRegisterSpace& registers, driver::ITimeSource& time, const ResolvedMailbox& mailbox, LegacyKind kind,
                             uint64_t polls)
    : registers_(registers), time_(time), mailbox_(mailbox), kind_(kind), polls_(polls) {}

SmuStatus LegacyMailbox::decode(LegacyKind kind, uint32_t response) {
  if (response == 1) return SmuStatus::Ok;
  if (response == 0) [[unlikely]] return SmuStatus::Timeout;
  if (response == 0xFE) [[unlikely]] return SmuStatus::NotSupported;
  if (kind == LegacyKind::Smu7Fusion && response == 0xFF) [[unlikely]] return SmuStatus::Failed;
  if (kind == LegacyKind::Smu7 && response == 0xFFFF) [[unlikely]] return SmuStatus::DeviceGone;
  return SmuStatus::Failed;
}

bool LegacyMailbox::wait_response(uint32_t* response) {
  return registers_.poll(time_, polls_, 1, [&] {
    *response = registers_.read32(mailbox_.response);
    return *response != 0;
  });
}

SmuStatus LegacyMailbox::send(uint16_t message, uint32_t argument, bool has_argument, uint32_t* result) {
  if (mailbox_.argument_count == 0) [[unlikely]] return SmuStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);
  uint32_t response = 0;
  if (kind_ == LegacyKind::Smu7Fusion) {
    if (has_argument) registers_.write32(mailbox_.arguments[0], argument);
    registers_.write32(mailbox_.message, message);
    if (!wait_response(&response)) [[unlikely]] return SmuStatus::Timeout;
    const SmuStatus status = decode(kind_, response);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    if (result) *result = registers_.read32(mailbox_.arguments[0]);
    return SmuStatus::Ok;
  }
  if (!wait_response(&response)) [[unlikely]] return SmuStatus::Timeout;
  if (kind_ == LegacyKind::Powerplay) {
    // Powerplay: response = 0, the argument (always written), the message.
    registers_.write32(mailbox_.response, 0);
    registers_.write32(mailbox_.arguments[0], argument);
  } else {
    // SMU 7 / SMU 8: the argument (if there is one), response = 0, the message.
    if (has_argument) registers_.write32(mailbox_.arguments[0], argument);
    registers_.write32(mailbox_.response, 0);
  }
  registers_.write32(mailbox_.message, message);
  if (!wait_response(&response)) [[unlikely]] return SmuStatus::Timeout;
  const SmuStatus status = decode(kind_, response);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (result) *result = registers_.read32(mailbox_.arguments[0]);
  return SmuStatus::Ok;
}

void send_debug_message(driver::IRegisterSpace& registers, const ResolvedMailbox& debug, uint32_t message, uint32_t parameter) {
  registers.write32(debug.arguments[0], parameter);
  registers.write32(debug.message, message);
  registers.write32(debug.response, 0);
}

bool pmfw_running(IAmdFwDevice& device, const SmuTraits& traits) {
  if (traits.firmware_flags == 0) [[unlikely]] return false;
  return (device.smn_read32(mp1_smn(traits.firmware_flags)) & 1u) != 0;
}

}  // namespace hardware::amd_fw
