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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPxp.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_xehpg {

namespace {

// MFX_WAIT with bit 9 (PXP sync) and bit 8 (MFX sync).
constexpr uint32_t kMfxWaitPxp = vcmd::mfx_wait::kHeader | (1u << 9) | (1u << 8);
// MI_FLUSH_DW with the immediate-data length: four dwords (DWord Length 2, the three dwords that follow).
constexpr uint32_t kFlushDwImm = (cmd::mi_flush_dw::kHeader & ~0x3fu) | 2u;
constexpr uint32_t kFlushProtectedMemoryEnable = 1u << 22, kFlushStoreIndex = 1u << 21, kFlushPostSyncStoreDword = 1u << 14;
constexpr uint32_t kFlushAddressGgtt = 1u << 2;

}  // namespace

PxpEvents decode_pxp_events(uint16_t events) {
  PxpEvents e;
  e.terminated = (events & kPxpEventTerminated) != 0;
  e.app_terminated = (events & kPxpEventAppTerminated) != 0;
  e.reset_complete = (events & kPxpEventResetComplete) != 0;
  e.unknown = static_cast<uint16_t>(events & ~kPxpEvents);
  return e;
}

XeHpgStatus emit_pxp_session_selection(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, uint32_t session,
                                       bool terminate) {
  if (!identity.valid() || !facts(identity.family()).pxp) [[unlikely]] return XeHpgStatus::Unsupported;
  if (session >= kPxpMaxSessions) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t words[kPxpTerminationDwords] = {
      kMfxWaitPxp, 0,                                                    // 1. stall for earlier PXP and media work
      kFlushDwImm, 0, 0, 0,                                              // 2. protected mode off
      cmd::mi_set_appid::kHeader | session, 0,                           // 3. select the session (bits 6:0)
      kMfxWaitPxp, 0,                                                    // 4.
      kFlushDwImm | kFlushProtectedMemoryEnable | kFlushStoreIndex | kFlushPostSyncStoreDword,   // 5. protected mode on, a store
      kPxpScratchPphwspOffset | kFlushAddressGgtt, 0, 0,                 //    into the PPHWSP scratch slot
      kMfxWaitPxp, 0,                                                    // 6. end of the session selection
      kPxpCryptoKeyExchangeHeader, 0,                                    // 7. termination: the key exchange
      kMfxWaitPxp, 0,
  };
  const uint32_t count = terminate ? kPxpTerminationDwords : kPxpSelectionDwords;
  if (!w.room(count)) [[unlikely]] return XeHpgStatus::NoSpace;
  return w.emit(ArrayView<const uint32_t>(words, count)) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

XeHpgStatus emit_pxp_termination_batch(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w,
                                       ArrayView<const uint32_t> sessions) {
  if (!identity.valid() || !facts(identity.family()).pxp) [[unlikely]] return XeHpgStatus::Unsupported;
  if (sessions.empty() || sessions.size() > kPxpMaxSessions) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t seen = 0;
  for (uint32_t s : sessions) {
    if (s >= kPxpMaxSessions || ((seen >> s) & 1u) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
    seen |= 1u << s;
  }
  if (!w.room(pxp_termination_batch_dwords(sessions.size()))) [[unlikely]] return XeHpgStatus::NoSpace;
  for (uint32_t s : sessions) {
    const XeHpgStatus status = emit_pxp_session_selection(identity, w, s, true);
    if (status != XeHpgStatus::Ok) [[unlikely]] return status;   // not reached: arguments and room were checked
  }
  return w.emit(intel_mem::cmd::kMiBatchBufferEnd) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

PxpGscStatus pxp_gsc_status(uint32_t code) {
  switch (code) {
    case 0: return PxpGscStatus::Success;
    case 0x1002: return PxpGscStatus::ApiVersion;
    case 0x100e: return PxpGscStatus::NotReady;
    case 0x101a:
    case 0x101f:
    case 0x1037: return PxpGscStatus::PlatformConfig;
    case 0x4013: return PxpGscStatus::NotPermitted;
    default: return PxpGscStatus::Other;
  }
}

namespace {

void write_header(ByteWriter& out, uint32_t command, uint32_t stream_id, uint32_t payload) {
  out.le32(kPxpApiVersion);
  out.le32(command);
  out.le32(stream_id);
  out.le32(payload);
}

}  // namespace

XeHpgStatus build_pxp_init_session(const PxpInitSession& request, ByteView out, uint32_t* bytes) {
  if (request.session >= kPxpMaxSessions || request.protection_mode != kPxpProtectionModeArbitrary) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (static_cast<uint8_t>(request.type) > static_cast<uint8_t>(PxpAppType::Arbitrary)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (out.size() < kPxpInitSessionRequestBytes) [[unlikely]] return XeHpgStatus::NoSpace;
  ByteWriter w(out);
  write_header(w, kPxpCmdInitSession, pxp_stream_id(request.session, request.type), kPxpInitSessionRequestBytes - kPxpHeaderBytes);
  w.le32(request.protection_mode);
  w.le32(request.sub_session);
  w.le32(request.init_flags);
  w.zeros(12 * 4);
  if (!w.ok()) [[unlikely]] return XeHpgStatus::NoSpace;   // not reached: the size was checked
  *bytes = static_cast<uint32_t>(w.position());
  return XeHpgStatus::Ok;
}

XeHpgStatus build_pxp_invalidate_stream_key(uint32_t session, PxpAppType type, ByteView out, uint32_t* bytes) {
  if (session >= kPxpMaxSessions || static_cast<uint8_t>(type) > static_cast<uint8_t>(PxpAppType::Arbitrary)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (out.size() < kPxpInvalidateRequestBytes) [[unlikely]] return XeHpgStatus::NoSpace;
  ByteWriter w(out);
  write_header(w, kPxpCmdInvalidateStreamKey, pxp_stream_id(session, type), kPxpInvalidateRequestBytes - kPxpHeaderBytes);
  w.zeros(3 * 4);
  if (!w.ok()) [[unlikely]] return XeHpgStatus::NoSpace;
  *bytes = static_cast<uint32_t>(w.position());
  return XeHpgStatus::Ok;
}

XeHpgStatus parse_pxp_reply(ConstByteView reply, uint32_t command, PxpReply* out) {
  if (reply.size() < kPxpHeaderBytes || reply.size() > kPxpMaxMessageBytes) [[unlikely]] return XeHpgStatus::Invalid;
  ByteReader r(reply);
  const uint32_t version = r.le32();
  PxpReply result;
  result.command = r.le32();
  result.status_code = r.le32();   // a reply carries the status where a request carries the stream ID
  result.payload_bytes = r.le32();
  if (!r.ok()) [[unlikely]] return XeHpgStatus::Invalid;
  result.status = pxp_gsc_status(result.status_code);
  if (result.command != command) [[unlikely]] return XeHpgStatus::Invalid;
  if (version != kPxpApiVersion && result.status != PxpGscStatus::ApiVersion) [[unlikely]] return XeHpgStatus::Invalid;
  if (result.payload_bytes != r.remaining()) [[unlikely]] return XeHpgStatus::Invalid;
  *out = result;
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
