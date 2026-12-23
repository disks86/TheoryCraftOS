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

// The two fixed-function media engines of the NV50 family that need no microcode (docs/Hardware/Nvidia/NV50Tesla.md 13.2, 13.4, 10.8;
// NV50Tesla.Video.md section 5): PMPEG (G80-GT200 except G98, and GT215: MPEG-2 IDCT and motion compensation, classes 3174 / 8274) and
// PCRYPT (PCIPHER, G84-G96 and GT200, class 74c1). For each: the init writes, the context image a channel gets when its first object of
// the engine's class is created, and the interrupt handler with its acknowledge.
//
// The functions only touch the engine's own registers; the device calls them under its lock, after the engine is out of reset (5.1).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv50 {

// ---- PMPEG (13.2) ----

inline constexpr uint32_t kMpegCtxswAck = 0x00b0e0, kMpegIntr = 0x00b100, kMpegIntrEn = 0x00b140, kMpegStatus = 0x00b200,
                          kMpegUnk220 = 0x00b220, kMpegType = 0x00b230, kMpegMethod = 0x00b234, kMpegData = 0x00b238,
                          kMpegConfig = 0x00b300, kMpegBindAck = 0x00b308, kMpegUnk314 = 0x00b314, kMpegEnable = 0x00b32c,
                          kMpegUnk390 = 0x00b390, kMpegUnk394 = 0x00b394, kMpegUnk398 = 0x00b398;
inline constexpr uint32_t kMpegConfigValue = 0x00801ec1;
inline constexpr uint32_t kMpegIntrBind = 1u << 24;        // status bit 24 with type 0x20 and method 0: an object bound for the first time
inline constexpr uint32_t kMpegTypeBind = 0x20;
inline constexpr uint64_t kMpegContextBytes = 512;         // 10.8
inline constexpr uint32_t kMpegContextWord70 = 0x00801ec1, kMpegContextWord7c = 0x0000037c;   // at byte offsets 0x70 and 0x7c
inline constexpr uint64_t kMediaIdleTimeoutUs = 2'000'000;

enum class Nv50MediaStatus : uint8_t {
  Ok,
  Timeout,       // PMPEG stayed busy (0xb200 bit 0) for 2 s after its init
  NoDevice,      // the GPU answered all-ones
  BadArgument,   // a context image that is too small or misaligned
};
const char* nv50_media_status_name(Nv50MediaStatus status);

// 13.2 step 1: 0xb32c = 0, 0xb314 = 0x100, 0xb0e0 = 0x1a, 0xb220 = 0x44, 0xb300 = 0x00801ec1, 0xb390/4/8 = 0, 0xb32c bit 0 set,
// 0xb100 = all ones (clear), 0xb140 = all ones (enable), then the wait for 0xb200 bit 0 clear (2 s).
[[nodiscard]] Nv50MediaStatus nv50_mpeg_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time);
// Stops PMPEG's interrupts (0xb140 = 0) before the engine is held in reset or the device stops.
void nv50_mpeg_fini(driver::IRegisterSpace& bar0);
// 10.8 / 13.2 step 2: writes the two non-zero words into a zeroed 512-byte context image (little-endian, as the GPU reads VRAM).
[[nodiscard]] Nv50MediaStatus nv50_mpeg_context_fill(ByteView image);

struct Nv50MpegInterrupt {
  uint32_t status = 0;     // 0xb100
  uint32_t type = 0;       // 0xb230
  uint32_t method = 0;     // 0xb234
  uint32_t data = 0;       // 0xb238
  bool bind = false;       // the first-bind case: 0xb308 = 0x100 written, nothing else to report
  uint32_t unhandled = 0;  // the status bits that are an error to report (all of them unless `bind`)
};
// 13.2 step 4. False (nothing written) when PMPEG has nothing pending (on GT215 INTR_0 bit 0 is shared with MSPPP) or reads all-ones.
// Otherwise the first-bind case is answered, then 0xb100 = status and 0xb230 = 1.
[[nodiscard]] bool nv50_mpeg_intr(driver::IRegisterSpace& bar0, Nv50MpegInterrupt* out);

// ---- PCRYPT (13.4, Video companion 5) ----

inline constexpr uint32_t kCryptUnk00c = 0x10200c, kCryptIntr = 0x102130, kCryptIntrEn = 0x102140, kCryptChannel = 0x102188,
                          kCryptMethod = 0x102190, kCryptData = 0x102194;
inline constexpr uint32_t kCryptUnk00cValue = 0x10;
inline constexpr uint32_t kCryptIntrEnValue = 0xffffffbf;   // every bit but 6
inline constexpr uint32_t kCryptInvalidState = 1u << 0, kCryptIllegalMethod = 1u << 1, kCryptIllegalClass = 1u << 2,
                          kCryptQuery = 1u << 7, kCryptFault = 1u << 8;
inline constexpr uint64_t kCryptContextBytes = 256;          // zero-filled (10.8)

// 13.4 init: 0x102130 = all ones (clear), 0x102140 = 0xffffffbf, 0x10200c = 0x10.
void nv50_crypt_init(driver::IRegisterSpace& bar0);
void nv50_crypt_fini(driver::IRegisterSpace& bar0);   // 0x102140 = 0

struct Nv50CryptInterrupt {
  uint32_t status = 0;      // 0x102130
  uint32_t method = 0;      // 0x102190
  uint32_t data = 0;        // 0x102194
  uint64_t instance = 0;    // the channel's instance block: 0x102188 bits 30:0 << 12
  bool query = false;       // bit 7: the QUERY interrupt a LAUNCH or QUERY_GET asked for (an event, not an error)
  uint32_t errors = 0;      // the other bits (INVALID_STATE, ILLEGAL_MTHD, ILLEGAL_CLASS, FAULT, unknown)
};
// Names the lowest error bit of `errors` ("INVALID_STATE", ..., "unknown").
const char* nv50_crypt_error_name(uint32_t errors);
// 13.4 interrupt: reads the status, method, data and channel, acknowledges (0x102130 = status, 0x10200c = 0x10). False (nothing written)
// when nothing is pending or the GPU reads all-ones.
[[nodiscard]] bool nv50_crypt_intr(driver::IRegisterSpace& bar0, Nv50CryptInterrupt* out);

}  // namespace hardware::nv_nv50
