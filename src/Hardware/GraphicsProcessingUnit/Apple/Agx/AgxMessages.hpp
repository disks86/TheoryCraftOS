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

// The messages of the firmware channels (Agx.md 10.9, Agx.Firmware.md 6): the device-control messages the driver sends (tags per firmware
// version, 8.1), and the decoding of what the firmware sends on its four rings: the event ring (faults, completion flags, timeouts, tiler
// growth, channel errors), the firmware log (six sub-rings by level and a payload buffer), the kernel trace and the statistics.
//
// Every decoder takes the raw ring entry as a view and checks its length; a short or malformed entry decodes to a "malformed" result instead
// of reading past it. Encoders write the whole message slot (zero filled) and fail on a slot of the wrong size.
#pragma once
#include <stdint.h>
#include "AgxIdentity.hpp"
#include "AgxStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::agx {

// --- Device control (to the firmware)

// The 24 context bytes of a GpuContextData the DestroyContext message copies (bytes 0, 1, 4 and 0x23 of the structure, 10.10).
struct AgxContextBytes {
  uint8_t byte0 = 0, byte1 = 0, byte4 = 0, byte23 = 0;
};

class AgxDeviceControl {
 public:
  explicit AgxDeviceControl(FirmwareLayout layout) : layout_(layout), tags_(device_control_tags(layout)) {}

  uint32_t message_bytes() const { return device_control_message_bytes(layout_); }
  const DeviceControlTags& tags() const { return tags_; }

  // Each writes a complete message into `out`, which must be exactly message_bytes() long (Invalid otherwise).
  [[nodiscard]] Status initialize(ByteView out) const;
  [[nodiscard]] Status grow_tvb_ack(ByteView out, uint32_t buffer_slot, uint32_t vm_slot, uint32_t counter, uint64_t halt_count) const;
  [[nodiscard]] Status recover_channel(ByteView out, uint32_t pipe_type, uint64_t queue_info, uint32_t event_value) const;
  // IdlePowerOff is defined by the firmware but the reference driver never sends it; encoded for completeness.
  [[nodiscard]] Status idle_power_off(ByteView out, uint32_t value) const;
  // DestroyContext: the field layout changed with 13.3 (10.9). With `context` all-0xff bytes 0 and 1 and a null address it is the object-cache
  // flush (10.10): see object_cache_flush().
  [[nodiscard]] Status destroy_context(ByteView out, const AgxContextBytes& context, uint64_t context_gpu) const;
  [[nodiscard]] Status object_cache_flush(ByteView out) const;

 private:
  FirmwareLayout layout_;
  DeviceControlTags tags_;
};

// --- Event ring (from the firmware)

namespace evt {
inline constexpr uint32_t kFault = 0, kFlag = 1, kTimeout = 4, kGrowTvb = 7, kChannelError = 8;
// Channel error types (10.9).
inline constexpr uint32_t kErrorMemory = 0, kErrorDmKilled = 1, kErrorAborted = 2, kErrorUnknown = 3;
}  // namespace evt

enum class AgxEventKind : uint8_t { Fault, Flag, Timeout, GrowTvb, ChannelError, Unknown, Malformed };

struct AgxEventMessage {
  AgxEventKind kind = AgxEventKind::Malformed;
  uint32_t tag = 0;
  uint32_t masks[4] = {};      // Flag: bit j of word i = slot 32 i + j
  // Timeout
  uint32_t counter = 0, timeout_unk = 0;
  int32_t timeout_slot = -1;   // -1: no culprit
  // GrowTVB
  uint32_t vm_slot = 0, buffer_slot = 0;   // (counter above)
  // ChannelError
  uint32_t error_type = 0, pipe_type = 0, slot = 0, value = 0;
};
// Decodes one event-ring entry (kEventMessageBytes). Tags 2, 3, 5, 6 and those above 8 are Unknown (logged and ignored, 10.9).
AgxEventMessage agx_decode_event(ConstByteView message);

// --- Firmware log (from the firmware)

// The six sub-rings are log levels; the reference driver maps them as below (the document says only that they are levels: see the status file).
enum class AgxLogLevel : uint8_t { Debug, Info, Notice, Warning, Error, Critical };
inline constexpr uint32_t kFirmwareLogTextBytes = 0xc8;
inline constexpr uint32_t kFirmwareLogEntryType = 2, kFirmwareLogPayloadType = 3;

struct AgxFirmwareLogLine {
  AgxLogLevel level = AgxLogLevel::Debug;
  uint32_t sequence = 0;
  uint64_t timestamp = 0;   // GPU timer ticks (24 MHz)
  StringView text;          // into the payload buffer; valid until the firmware reuses the entry
};
enum class AgxLogDecode : uint8_t { Line, BadEntryType, BadIndex, BadPayloadType, NotTerminated };
// Decodes ring entry `entry` of sub-ring `subring` (0..5) against the payload buffer (6 x 0x100 entries of 0xd8 bytes). Anything but Line
// is skipped by the caller (counted).
AgxLogDecode agx_decode_firmware_log(uint32_t subring, ConstByteView entry, ConstByteView payloads, AgxFirmwareLogLine* out);

// --- Kernel trace (from the firmware; the reference driver disables tracing and expects none)

struct AgxKernelTrace {
  uint32_t type = 0;
  uint64_t timestamp = 0;
  uint64_t args[4] = {};
  uint8_t code = 0, channel = 0, thread = 0;
  uint64_t flags = 0;
};
[[nodiscard]] bool agx_decode_kernel_trace(ConstByteView message, AgxKernelTrace* out);

// --- Statistics (from the firmware; only logged)

namespace stats {
inline constexpr uint32_t kPower = 0, kPowerOn = 2, kPowerOff = 3, kUtilization = 4, kAveragePower = 9, kTemperature = 0xa, kPowerState = 0xb,
                          kFirmwareBusy = 0xc, kPstateRange = 0xd, kTemperatureSensor = 0xe;
inline constexpr uint32_t kPowerOffset = 0x1c;   // the power value of tag 0 (u64), the only field offset the document gives
}  // namespace stats

struct AgxStatistic {
  uint32_t tag = 0;
  const char* name = "unknown";
  bool has_power = false;
  uint64_t power = 0;        // tag 0: in 1/8192 mW
  ConstByteView payload;     // the rest, undecoded (the document gives no other offsets: see the status file)
};
[[nodiscard]] bool agx_decode_statistic(ConstByteView message, AgxStatistic* out);
const char* agx_statistic_name(uint32_t tag);

}  // namespace hardware::agx
