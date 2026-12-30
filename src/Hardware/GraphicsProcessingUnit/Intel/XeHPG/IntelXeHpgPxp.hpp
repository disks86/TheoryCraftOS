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

// The pieces of protected content (docs/Hardware/Intel/XeHPG.md 13.2) that do not need the GSC firmware to be running (item K2a):
//
//  - the KCR registers of the media GT: KCR_INIT's masked "allow display writes" bit set at init and cleared at teardown, the
//    session-in-play bit of a session in KCR_SIP, the KCR interrupt events (bits 1 to 3 of the 16-bit "other" class, instance 4) and
//    the values written into CRYPTO_RSVD_INTR_ENABLE / _MASK (bits 31:16, the lower half kept);
//  - the session-selection and termination commands of a video decode engine (steps 1 to 7 of 13.2) and a whole termination batch;
//  - the PXP messages to the GSC firmware (API 4.3): INIT_SESSION and INVALIDATE_STREAM_KEY requests and their replies, with every
//    length and field of an untrusted reply checked.
//
// What needs the running GSC (sending the messages through GSC_HECI_CMD_PKT, the HuC authentication that must come first) and the
// state machine over these pieces (item K2b) wait for G4b; see the status file.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

// --- KCR registers (media GT, plain; 13.2).
inline constexpr uint32_t kPxpKcrInit = 0x3860f0;            // masked
inline constexpr uint32_t kPxpKcrAllowDisplayWrites = 1u << 14;
inline constexpr uint32_t kPxpKcrSip = 0x386260;             // bit n: session n in play
inline constexpr uint32_t kPxpKcrGlobalTerminate = 0x3860f8; // write 1
inline constexpr uint32_t kPxpCryptoIntrEnable = 0x190040;   // bits 31:16
inline constexpr uint32_t kPxpCryptoIntrMask = 0x1900f0;     // bits 31:16
inline constexpr uint32_t kPxpKcrInterruptInstance = 4;      // interrupt identity: class 4 "other", instance 4

// KCR interrupt events (the 16-bit event field).
inline constexpr uint16_t kPxpEventTerminated = 1u << 1;      // the hardware tore the sessions down (a power event)
inline constexpr uint16_t kPxpEventAppTerminated = 1u << 2;   // application terminated at the firmware's request
inline constexpr uint16_t kPxpEventResetComplete = 1u << 3;   // PXP state reset complete
inline constexpr uint16_t kPxpEvents = kPxpEventTerminated | kPxpEventAppTerminated | kPxpEventResetComplete;

inline constexpr uint32_t kPxpMaxSessions = 32;             // KCR_SIP has one bit per session
inline constexpr uint32_t kPxpDefaultSession = 15;          // the kernel's default session
inline constexpr uint32_t kPxpSipWaitUs = 250000;           // poll KCR_SIP for a session to start (xe: 250 ms)

// KCR_INIT written to set (init) or clear (teardown) "allow display writes": the bit and its mask in bits 31:16.
[[nodiscard]] constexpr uint32_t pxp_kcr_init_value(bool allow) {
  return (kPxpKcrAllowDisplayWrites << 16) | (allow ? kPxpKcrAllowDisplayWrites : 0u);
}
// The interrupt registers with the KCR events on (or off): bits 31:16 replaced, bits 15:0 (other units' events) kept.
[[nodiscard]] constexpr uint32_t pxp_interrupt_enable_value(uint32_t old, bool on) {
  return (old & 0xffffu) | (on ? (uint32_t{kPxpEvents} << 16) : 0u);
}
[[nodiscard]] constexpr uint32_t pxp_interrupt_mask_value(uint32_t old, bool on) {
  return (old & 0xffffu) | ((on ? (~uint32_t{kPxpEvents} & 0xffffu) : 0xffffu) << 16);
}
// Whether session `id` is in play in a KCR_SIP value (false for an id KCR_SIP has no bit for).
[[nodiscard]] constexpr bool pxp_session_in_play(uint32_t sip, uint32_t id) { return id < kPxpMaxSessions && ((sip >> id) & 1u) != 0; }

struct PxpEvents {
  bool terminated = false;        // bit 1
  bool app_terminated = false;    // bit 2
  bool reset_complete = false;    // bit 3
  uint16_t unknown = 0;           // bits the document gives no meaning (reported, not acted on)
};
[[nodiscard]] PxpEvents decode_pxp_events(uint16_t events);

// --- Commands on a video decode engine (13.2 steps 1 to 7).
inline constexpr uint32_t kPxpMfxWaitDwords = 2;        // MFX_WAIT with PXP and MFX sync, a zero dword
inline constexpr uint32_t kPxpSelectionDwords = 2 + 4 + 2 + 2 + 4 + 2;   // steps 1 to 6
inline constexpr uint32_t kPxpTerminationDwords = kPxpSelectionDwords + 2 + 2;   // + CRYPTO_KEY_EXCHANGE, MFX_WAIT
inline constexpr uint32_t kPxpCryptoKeyExchangeHeader = (3u << 29) | (2u << 27) | (6u << 24) | (9u << 16);   // video, subtype 2, op 6, sub 9
inline constexpr uint32_t kPxpScratchPphwspOffset = 0x100;   // step 5: PPHWSP dword 0x40, a scratch slot

// Steps 1 to 6 (select `session`, < 32) and, with `terminate`, step 7's CRYPTO_KEY_EXCHANGE and MFX_WAIT. Nothing is written on
// failure: BadArgument for a session KCR_SIP has no bit for, Unsupported on a part without PXP (DG2, ATS-M), NoSpace for a full writer.
[[nodiscard]] XeHpgStatus emit_pxp_session_selection(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, uint32_t session,
                                                     bool terminate);
// A termination batch: steps 1 to 7 for each session (at least one, no session twice), then MI_BATCH_BUFFER_END.
[[nodiscard]] XeHpgStatus emit_pxp_termination_batch(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w,
                                                     ArrayView<const uint32_t> sessions);
[[nodiscard]] constexpr uint64_t pxp_termination_batch_dwords(uint64_t sessions) { return sessions * kPxpTerminationDwords + 1; }

// --- PXP messages to the GSC firmware (HECI address 17, API 4.3; 13.2).
inline constexpr uint32_t kPxpHeciAddress = 17;
inline constexpr uint32_t kPxpApiVersion = (4u << 16) | 3u;
inline constexpr uint32_t kPxpCmdInvalidateStreamKey = 0x07;
inline constexpr uint32_t kPxpCmdInitSession = 0x36;
inline constexpr uint32_t kPxpHeaderBytes = 16;
inline constexpr uint32_t kPxpMaxMessageBytes = 64 * 1024;
inline constexpr uint32_t kPxpProtectionModeArbitrary = 2;   // INIT_SESSION protection mode: arbitrary-session mode
inline constexpr uint32_t kPxpInitSessionRequestBytes = kPxpHeaderBytes + 15 * 4;   // mode, sub-session, flags, 12 reserved
inline constexpr uint32_t kPxpInitSessionReplyBytes = kPxpHeaderBytes + 8 * 4;      // header with status, 8 reserved
inline constexpr uint32_t kPxpInvalidateRequestBytes = kPxpHeaderBytes + 3 * 4;     // header, 3 reserved

enum class PxpAppType : uint8_t { HardwareDrm = 0, Arbitrary = 1 };   // stream ID bit 1: 0 the display-capable session

// The firmware's status codes.
enum class PxpGscStatus : uint8_t { Success, ApiVersion, NotReady, PlatformConfig, NotPermitted, Other };
[[nodiscard]] PxpGscStatus pxp_gsc_status(uint32_t code);

// Stream ID: bit 0 valid, bit 1 application type, bits 17:2 the session (< 32 here, as KCR_SIP bounds it).
[[nodiscard]] constexpr uint32_t pxp_stream_id(uint32_t session, PxpAppType type) {
  return 1u | (static_cast<uint32_t>(type) << 1) | ((session & 0xffffu) << 2);
}

struct PxpInitSession {
  uint32_t session = kPxpDefaultSession;
  PxpAppType type = PxpAppType::HardwareDrm;
  uint32_t protection_mode = kPxpProtectionModeArbitrary;
  uint32_t sub_session = 0;
  uint32_t init_flags = 0;
};
// The request into `out` (at least kPxpInitSessionRequestBytes); `*bytes` the length written. BadArgument for a session above 31 or a
// protection mode other than 2 (the only one the document names), NoSpace for a short buffer (nothing written).
[[nodiscard]] XeHpgStatus build_pxp_init_session(const PxpInitSession& request, ByteView out, uint32_t* bytes);
[[nodiscard]] XeHpgStatus build_pxp_invalidate_stream_key(uint32_t session, PxpAppType type, ByteView out, uint32_t* bytes);

struct PxpReply {
  uint32_t command = 0;
  uint32_t status_code = 0;
  PxpGscStatus status = PxpGscStatus::Other;
  uint32_t payload_bytes = 0;
};
// A reply of the GSC firmware (untrusted). Invalid for a reply shorter than the header, longer than 64 KiB, of another API version
// (unless the status is the API version error, which a firmware of another version sends), for another command, or whose length field
// does not match the bytes received; Ok otherwise, with the status decoded (the caller acts on `status`).
[[nodiscard]] XeHpgStatus parse_pxp_reply(ConstByteView reply, uint32_t command, PxpReply* out);

}  // namespace hardware::intel_xehpg
