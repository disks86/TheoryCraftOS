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

// The IBs of the bring-up IB tests (docs/Hardware/AMD/VideoCodecs.md section 18 item 8) and the kernel's own decode messages:
//
//  - UVD and VCN 1-3 decode: a create and a destroy message for a dummy H.264 session, each passed to the firmware by a 16-dword IB of
//    GPCOM register writes (DATA0 = address bits 31:0, DATA1 = bits 63:32, CMD = message buffer, then UVD_NO_OP pairs). The UVD message
//    is the `ruvd_msg` form of VideoCodecs.Legacy.md 2.3; the VCN message the `rvcn_dec_message_header_t` + create form of
//    VideoCodecs.DecodeMessages.md.
//  - VCN 4+: the same VCN messages in the unified-queue decode package (AmdVideoDecodePackage).
//  - Encode: session info, task info, OP_INITIALIZE (create) or OP_CLOSE_SESSION (destroy): in the VCN form (RENCODE_*, wrapped in an
//    encode engine-info packet on VCN 4+) or the UVD-ENC form (RENC_UVD_*). VCE: session + create + feedback, and session + feedback +
//    destroy (VideoCodecs.Legacy.md 1.7), padded with zeros to 1024 dwords.
//  - JPEG: PACKETJ(JPEG_PITCH), 0xDEADBEEF, then NOP pairs to 16 dwords.
//
// The builders write into caller views and never allocate; submission, the fence wait and the read-back belong to the ring objects.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodePackage.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

enum class TestMessage : uint8_t { Create, Destroy };

// --- decode messages

inline constexpr uint32_t kTestMessageDwords = 256;            // the messages fill 1 KiB; every dword after the fields is 0
inline constexpr uint32_t kTestWidth = 0x780, kTestHeight = 0x440;   // 1920 x 1088
inline constexpr uint32_t kUvdTestMessageSize = 0xDE4;          // ruvd_msg.size (3556 bytes)
inline constexpr uint32_t kUvdTestDpbSize = 0x01B37000;         // body.create.dpb_size
inline constexpr uint32_t kUvdMsgCreate = 0, kUvdMsgDestroy = 2;
inline constexpr uint32_t kRdecodeMessageCreate = 1;            // rvcn_dec_message_index_t.message_id of the create body
inline constexpr uint32_t kRdecodeCodecH264Perf = 7;            // RDECODE_CODEC_H264_PERF
inline constexpr uint32_t kRvcnHeaderBytes = 40, kRvcnHeaderNoIndexBytes = 24, kRvcnCreateBytes = 16;

// ruvd_msg: size 0xDE4, msg_type, stream_handle, then (create) stream_type H.264 (0), width 1920 at dword 7, height 1088 at dword 8 and the
// DPB size at dword 10. False (nothing written) when the view is shorter than kTestMessageDwords or the handle is 0 (the firmware and the
// unit's own checker treat handle 0 as no session).
[[nodiscard]] bool uvd_test_message(ArrayView<uint32_t> out, TestMessage kind, uint32_t handle);
// rvcn_dec_message_header_t: header_size 40; create: total_size 56, one buffer (index {CREATE, 40, 16, 0}) and the create body
// {H264_PERF, 0, 1920, 1088}; destroy: total_size 24 (the header without its index), no buffer. Same refusals.
[[nodiscard]] bool vcn_test_message(ArrayView<uint32_t> out, TestMessage kind, uint32_t handle);

// The 16-dword IB that hands a message to a UVD or VCN 1-3 decoder: PACKET0(DATA0), lo, PACKET0(DATA1), hi, PACKET0(CMD), 0
// (RDECODE_CMD_MSG_BUFFER), five PACKET0(UVD_NO_OP), 0 pairs. The IB carries the plain command number (no KMD bit, which only the ring's own
// GPCOM commands have). False (nothing usable written) when the view is short.
inline constexpr uint32_t kDecodeMessageIbDwords = 16;
[[nodiscard]] bool decode_message_ib(DwordWriter& w, const DecodeRingRegs& r, uint64_t message_address);
// VCN 4+: the unified decode IB with only the message buffer.
[[nodiscard]] bool unified_message_ib(DwordWriter& w, uint64_t message_address, bool signature);

// --- encode

namespace enc_op {
inline constexpr uint32_t kSessionInfo = 0x1, kTaskInfo = 0x2;
inline constexpr uint32_t kVcnInitialize = 0x01000001, kVcnCloseSession = 0x01000002;      // RENCODE_IB_OP_*
inline constexpr uint32_t kUvdEncInitialize = 0x08000001, kUvdEncCloseSession = 0x08000002; // RENC_UVD_IB_OP_*
inline constexpr uint32_t kVcnEngineTypeEncode = 1;                                         // RENCODE_ENGINE_TYPE_ENCODE
inline constexpr uint32_t kUvdEncInterfaceVersion = (1u << 16) | 1u;                         // RENC_UVD_FW_INTERFACE 1.1
}  // namespace enc_op

struct EncodeTestIb {
  uint32_t interface_version = 0;   // VCN: encoder_interface_version() of the firmware; UVD-ENC: kUvdEncInterfaceVersion
  uint64_t session_buffer = 0;      // the session buffer (read and written by the engine)
  uint32_t task_id = 0;
  uint32_t allowed_max_num_feedbacks = 0;
};

// VCN encode (VCN 1-3 encode ring; VCN 4+ in an engine-info packet of type encode, with the optional signature):
//   session info {0x18, 1, interface version, buffer hi, buffer lo, engine type: RENCODE_ENGINE_TYPE_ENCODE on VCN 1/2, 0 from VCN 3 on},
//   task info {0x14, 2, task size, task id, allowed feedbacks}, the operation {8, OP}.
// The task size counts the task-info packet and every packet after it (28 bytes here), not the session info. The model picks the form
// (bare on VCN 1.0 to 3.x, wrapped from VCN 4.0 on; `signature` applies to the wrapped form only). False for VcnModel::None, a session
// buffer of 0, or a short view. Whether the instance has an encoder at all (VCN 3.0.33 has none) is the caller's check (VcnTraits).
[[nodiscard]] bool vcn_encode_test_ib(DwordWriter& w, VcnModel vcn, TestMessage kind, const EncodeTestIb& ib, bool signature);
// UVD-ENC (UVD 6 and 7 encode rings): session info {0x18, 1, 0, interface version, hi, lo}, task info, {8, RENC_UVD_IB_OP_*}.
[[nodiscard]] bool uvd_encode_test_ib(DwordWriter& w, TestMessage kind, const EncodeTestIb& ib);

// VCE: create = session {0x0C, 1, handle}, create {0x30 or 0x40, 0x01000001, 0, 0x42, 0x0A, 1, 0x80, 0x60, 0x100, 0x100, 0x0C, 0, and four
// zero pre-encode dwords with firmware major >= 52}, feedback {0x14, 0x05000005, hi, lo, 1}; destroy = session, feedback,
// {0x08, 0x02000001}. The IB is padded with zeros to kVceTestIbDwords. The feedback address is a scratch slot the engine writes (the
// kernel uses the IB's own address + 1024 bytes).
inline constexpr uint32_t kVceTestIbDwords = 1024;
inline constexpr uint32_t kVceSession = 0x00000001, kVceCreate = 0x01000001, kVceDestroy = 0x02000001, kVceFeedback = 0x05000005;
[[nodiscard]] bool vce_test_ib(ArrayView<uint32_t> out, TestMessage kind, uint32_t handle, bool create_preencode, uint64_t feedback_address);

// --- JPEG

inline constexpr uint32_t kJpegIbTestValue = 0xDEADBEEFu, kJpegTestIbDwords = 16;
// PACKETJ(JPEG_PITCH, 0, 0, TYPE0), 0xDEADBEEF, then seven PACKETJ NOP pairs. The test passes when JPEG_PITCH reads back kJpegIbTestValue
// after the IB's fence (the ring test wrote kRingTestSeed before).
[[nodiscard]] bool jpeg_test_ib(DwordWriter& w, const JpegRingRegs& r);

}  // namespace hardware::amd_video
