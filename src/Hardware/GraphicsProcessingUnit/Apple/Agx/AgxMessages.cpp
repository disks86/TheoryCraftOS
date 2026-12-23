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

#include "AgxMessages.hpp"
#include "AgxChannel.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {
// Writes the rest of the slot with zeros and reports whether everything fitted.
Status finish(ByteWriter& writer) {
  writer.zeros(writer.space());
  return writer.ok() ? Status::Ok : Status::Invalid;
}
}  // namespace

// --- Device control

Status AgxDeviceControl::initialize(ByteView out) const {
  if (out.size() != message_bytes()) [[unlikely]] return Status::Invalid;
  ByteWriter w(out);
  w.le32(tags_.initialize);
  return finish(w);
}

Status AgxDeviceControl::grow_tvb_ack(ByteView out, uint32_t buffer_slot, uint32_t vm_slot, uint32_t counter, uint64_t halt_count) const {
  if (out.size() != message_bytes()) [[unlikely]] return Status::Invalid;
  ByteWriter w(out);
  w.le32(tags_.grow_tvb_ack);
  w.le32(1);
  w.le32(buffer_slot);
  w.le32(vm_slot);
  w.le32(counter);
  w.le32(0);   // subpipe
  w.le64(halt_count);
  return finish(w);
}

Status AgxDeviceControl::recover_channel(ByteView out, uint32_t pipe_type, uint64_t queue_info, uint32_t event_value) const {
  if (out.size() != message_bytes()) [[unlikely]] return Status::Invalid;
  ByteWriter w(out);
  w.le32(tags_.recover_channel);
  w.le32(pipe_type);
  w.le64(queue_info);
  w.le32(event_value);
  return finish(w);
}

Status AgxDeviceControl::idle_power_off(ByteView out, uint32_t value) const {
  if (out.size() != message_bytes()) [[unlikely]] return Status::Invalid;
  ByteWriter w(out);
  w.le32(tags_.idle_power_off);
  w.le32(value);
  return finish(w);
}

Status AgxDeviceControl::destroy_context(ByteView out, const AgxContextBytes& context, uint64_t context_gpu) const {
  if (out.size() != message_bytes()) [[unlikely]] return Status::Invalid;
  ByteWriter w(out);
  w.le32(tags_.destroy_context);
  w.le32(0);
  w.u8(context.byte23);
  if (layout_.version >= FirmwareVersion::V13_3) {
    w.le32(0);   // at 9, unaligned
    w.le32(0);   // at 0xd
    w.u8(context.byte0);
    w.u8(context.byte1);
    w.u8(context.byte4);
    w.le64(context_gpu);   // at 0x14
  } else {
    w.zeros(3);
    w.le32(0);   // at 0xc
    w.le32(0);   // at 0x10
    w.u8(context.byte0);
    w.u8(context.byte1);
    w.u8(context.byte4);
    w.zeros(1);
    w.le32(0);   // at 0x18
    w.le64(context_gpu);   // at 0x1c
  }
  return finish(w);
}

Status AgxDeviceControl::object_cache_flush(ByteView out) const {
  AgxContextBytes flush;
  flush.byte0 = 0xff;
  flush.byte1 = 0xff;
  return destroy_context(out, flush, 0);
}

// --- Event ring

AgxEventMessage agx_decode_event(ConstByteView message) {
  AgxEventMessage out;
  if (message.size() < channel::kEventMessageBytes) [[unlikely]] return out;
  ByteReader r(message);
  out.tag = r.le32();
  switch (out.tag) {
    case evt::kFault: out.kind = AgxEventKind::Fault; break;
    case evt::kFlag:
      out.kind = AgxEventKind::Flag;
      for (uint32_t& mask : out.masks) mask = r.le32();
      break;
    case evt::kTimeout:
      out.kind = AgxEventKind::Timeout;
      out.counter = r.le32();
      out.timeout_unk = r.le32();
      out.timeout_slot = static_cast<int32_t>(r.le32());
      break;
    case evt::kGrowTvb:
      out.kind = AgxEventKind::GrowTvb;
      out.vm_slot = r.le32();
      out.buffer_slot = r.le32();
      out.counter = r.le32();
      break;
    case evt::kChannelError:
      out.kind = AgxEventKind::ChannelError;
      out.error_type = r.le32();
      out.pipe_type = r.le32();
      out.slot = r.le32();
      out.value = r.le32();
      break;
    default: out.kind = AgxEventKind::Unknown; break;
  }
  if (!r.ok()) [[unlikely]] out.kind = AgxEventKind::Malformed;
  return out;
}

// --- Firmware log

AgxLogDecode agx_decode_firmware_log(uint32_t subring, ConstByteView entry, ConstByteView payloads, AgxFirmwareLogLine* out) {
  ByteReader r(entry);
  const uint32_t type = r.le32();
  r.skip(4);
  const uint64_t index = r.le64();
  if (!r.ok() || type != kFirmwareLogEntryType) return AgxLogDecode::BadEntryType;
  if (subring >= channel::kFirmwareLogSubrings || index >= channel::kFirmwareLogMessages) return AgxLogDecode::BadIndex;
  ConstByteView payload;
  const uint64_t at = (uint64_t{subring} * channel::kFirmwareLogMessages + index) * channel::kFirmwareLogPayloadBytes;
  if (!payloads.try_subview(at, channel::kFirmwareLogPayloadBytes, &payload)) [[unlikely]] return AgxLogDecode::BadIndex;
  ByteReader p(payload);
  const uint32_t payload_type = p.le32();
  out->sequence = p.le32();
  out->timestamp = p.le64();
  const ConstByteView text = p.take(kFirmwareLogTextBytes);
  if (!p.ok() || payload_type != kFirmwareLogPayloadType) return AgxLogDecode::BadPayloadType;
  uint64_t length = 0;
  while (length < text.size() && text[length] != 0) ++length;
  if (length == text.size()) return AgxLogDecode::NotTerminated;
  out->level = static_cast<AgxLogLevel>(subring);
  out->text = StringView(text.first(length));
  return AgxLogDecode::Line;
}

// --- Kernel trace

bool agx_decode_kernel_trace(ConstByteView message, AgxKernelTrace* out) {
  if (message.size() < channel::kKernelTraceMessageBytes) [[unlikely]] return false;
  ByteReader r(message);
  out->type = r.le32();
  out->timestamp = r.le64();   // at 4, unaligned
  for (uint64_t& arg : out->args) arg = r.le64();
  out->code = r.u8();
  out->channel = r.u8();
  r.skip(1);
  out->thread = r.u8();
  out->flags = r.le64();
  return r.ok();
}

// --- Statistics

const char* agx_statistic_name(uint32_t tag) {
  constexpr const char* kNames[] = {"power",       "unknown 1",          "power on",       "power off",    "utilization",
                                    "unknown 5",   "unknown 6",          "unknown 7",      "unknown 8",    "average power",
                                    "temperature", "power state",        "firmware busy",  "p-state range", "temperature sensor"};
  return tag < sizeof(kNames) / sizeof(kNames[0]) ? kNames[tag] : "unknown";
}

bool agx_decode_statistic(ConstByteView message, AgxStatistic* out) {
  if (message.size() < 4) [[unlikely]] return false;
  ByteReader r(message);
  out->tag = r.le32();
  out->name = agx_statistic_name(out->tag);
  out->payload = message.subview(4);
  out->has_power = false;
  out->power = 0;
  if (out->tag == stats::kPower) {
    ConstByteView power;
    if (!message.try_subview(stats::kPowerOffset, 8, &power)) [[unlikely]] return false;
    ByteReader p(power);
    out->power = p.le64();
    out->has_power = true;
  }
  return true;
}

}  // namespace hardware::agx
