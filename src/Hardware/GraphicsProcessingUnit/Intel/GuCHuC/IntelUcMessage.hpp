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

// The HXG message header every host/GuC message starts with, over MMIO or inside a CT message (docs/Hardware/Intel/GuCHuC.md 8.5), and the
// KLV header word (Abi section 5). Pure functions on dwords.
#pragma once
#include <stdint.h>

namespace hardware::intel_uc {

enum class HxgOrigin : uint8_t { Host = 0, Guc = 1 };
enum class HxgType : uint8_t {
  Request = 0,
  Event = 1,
  FastRequest = 2,
  NoResponseBusy = 3,
  NoResponseRetry = 5,
  ResponseFailure = 6,
  ResponseSuccess = 7,
};

inline constexpr uint32_t kHxgOriginShift = 31;
inline constexpr uint32_t kHxgTypeShift = 28;
inline constexpr uint32_t kHxgTypeMask = 0x7u << kHxgTypeShift;
inline constexpr uint32_t kHxgAuxMask = 0x0FFFFFFF;
inline constexpr uint32_t kHxgData0Shift = 16;
inline constexpr uint32_t kHxgData0Mask = 0xFFF;    // request/event/fast request: 27:16
inline constexpr uint32_t kHxgActionMask = 0xFFFF;  // 15:0
inline constexpr uint32_t kHxgMaxMmioDwords = 4;

constexpr uint32_t hxg_header(HxgOrigin origin, HxgType type, uint32_t aux) {
  return (uint32_t{static_cast<uint8_t>(origin)} << kHxgOriginShift) | (uint32_t{static_cast<uint8_t>(type)} << kHxgTypeShift) | (aux & kHxgAuxMask);
}
// A request, fast request or event header: 27:16 DATA0, 15:0 ACTION.
constexpr uint32_t hxg_request(HxgType type, uint16_t action, uint32_t data0 = 0, HxgOrigin origin = HxgOrigin::Host) {
  return hxg_header(origin, type, ((data0 & kHxgData0Mask) << kHxgData0Shift) | action);
}

constexpr HxgOrigin hxg_origin(uint32_t header) { return static_cast<HxgOrigin>(header >> kHxgOriginShift); }
constexpr HxgType hxg_type(uint32_t header) { return static_cast<HxgType>((header & kHxgTypeMask) >> kHxgTypeShift); }
constexpr uint32_t hxg_aux(uint32_t header) { return header & kHxgAuxMask; }
constexpr uint16_t hxg_action(uint32_t header) { return static_cast<uint16_t>(header & kHxgActionMask); }
constexpr uint32_t hxg_request_data0(uint32_t header) { return (header >> kHxgData0Shift) & kHxgData0Mask; }
// Success: 27:0 DATA0. Failure: 27:16 hint, 15:0 error. Retry: 27:0 reason. Busy: 27:0 counter.
constexpr uint32_t hxg_success_data0(uint32_t header) { return header & kHxgAuxMask; }
constexpr uint16_t hxg_failure_error(uint32_t header) { return static_cast<uint16_t>(header & 0xFFFF); }
constexpr uint16_t hxg_failure_hint(uint32_t header) { return static_cast<uint16_t>((header >> 16) & 0xFFF); }
constexpr bool hxg_is_response(HxgType type) { return type == HxgType::ResponseSuccess || type == HxgType::ResponseFailure; }

// KLV header: key in 31:16, value length in dwords in 15:0.
constexpr uint32_t klv_header(uint16_t key, uint16_t length) { return (uint32_t{key} << 16) | length; }
constexpr uint16_t klv_key(uint32_t header) { return static_cast<uint16_t>(header >> 16); }
constexpr uint16_t klv_length(uint32_t header) { return static_cast<uint16_t>(header & 0xFFFF); }

}  // namespace hardware::intel_uc
