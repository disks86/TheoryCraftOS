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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"

namespace hardware::amd_video {
namespace {

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

bool vcn_bare_encoder(VcnModel vcn) {
  return vcn == VcnModel::Vcn10 || vcn == VcnModel::Vcn20 || vcn == VcnModel::Vcn25 || vcn == VcnModel::Vcn30;
}
bool vcn_unified(VcnModel vcn) { return vcn != VcnModel::None && !vcn_bare_encoder(vcn); }

// Task info then the operation; the task size (task info + operation) is patched in after the operation.
void task_and_operation(DwordWriter& w, const EncodeTestIb& ib, uint32_t operation) {
  const uint64_t task_at = w.position();
  w.put(0x14);
  w.put(enc_op::kTaskInfo);
  w.put(0);   // task size, below
  w.put(ib.task_id);
  w.put(ib.allowed_max_num_feedbacks);
  w.put(0x08);
  w.put(operation);
  (void)w.patch(task_at + 2, static_cast<uint32_t>((w.position() - task_at) * 4));   // fails only after a short view, which w.ok() reports
}

}  // namespace

bool uvd_test_message(ArrayView<uint32_t> out, TestMessage kind, uint32_t handle) {
  if (out.size() < kTestMessageDwords || handle == 0) [[unlikely]] return false;
  ArrayView<uint32_t> msg = out.first(kTestMessageDwords);
  for (uint32_t& word : msg) word = 0;
  msg[0] = kUvdTestMessageSize;
  msg[1] = kind == TestMessage::Create ? kUvdMsgCreate : kUvdMsgDestroy;
  msg[2] = handle;
  if (kind == TestMessage::Create) {
    // body.create (ruvd_msg offset 0x10): stream_type 0 (H.264), session_flags 0, asic_id 0, width, height, dpb_buffer 0, dpb_size.
    msg[7] = kTestWidth;
    msg[8] = kTestHeight;
    msg[10] = kUvdTestDpbSize;
  }
  return true;
}

bool vcn_test_message(ArrayView<uint32_t> out, TestMessage kind, uint32_t handle) {
  if (out.size() < kTestMessageDwords || handle == 0) [[unlikely]] return false;
  ArrayView<uint32_t> msg = out.first(kTestMessageDwords);
  for (uint32_t& word : msg) word = 0;
  // rvcn_dec_message_header_t: header_size, total_size, num_buffers, msg_type, stream_handle, status_report_feedback_number, index[1].
  msg[0] = kRvcnHeaderBytes;
  msg[4] = handle;
  if (kind == TestMessage::Create) {
    msg[1] = kRvcnHeaderBytes + kRvcnCreateBytes;
    msg[2] = 1;
    msg[3] = 0;   // RDECODE_MSG_CREATE
    msg[6] = kRdecodeMessageCreate;
    msg[7] = kRvcnHeaderBytes;   // the create body follows the header
    msg[8] = kRvcnCreateBytes;
    msg[9] = 0;                  // filled
    // rvcn_dec_message_create_t: stream_type, session_flags, width_in_samples, height_in_samples.
    msg[10] = kRdecodeCodecH264Perf;
    msg[12] = kTestWidth;
    msg[13] = kTestHeight;
  } else {
    msg[1] = kRvcnHeaderNoIndexBytes;
    msg[3] = 2;   // RDECODE_MSG_DESTROY
  }
  return true;
}

bool decode_message_ib(DwordWriter& w, const DecodeRingRegs& r, uint64_t message_address) {
  const uint64_t start = w.position();
  w.put(packet0(r.data0));
  w.put(lo32(message_address));
  w.put(packet0(r.data1));
  w.put(hi32(message_address));
  w.put(packet0(r.cmd));
  w.put(0);   // RDECODE_CMD_MSG_BUFFER / RUVD_CMD_MSG_BUFFER
  while (w.ok() && w.position() - start < kDecodeMessageIbDwords) {
    w.put(packet0(r.no_op));
    w.put(0);
  }
  return w.ok();
}

bool unified_message_ib(DwordWriter& w, uint64_t message_address, bool signature) {
  DecodeBuffers buffers;
  buffers.message = message_address;
  return unified_decode_ib(w, buffers, signature);
}

bool vcn_encode_test_ib(DwordWriter& w, VcnModel vcn, TestMessage kind, const EncodeTestIb& ib, bool signature) {
  if (vcn == VcnModel::None || ib.session_buffer == 0) [[unlikely]] return false;
  const bool unified = vcn_unified(vcn);
  UnifiedIb wrapper;
  if (unified) wrapper = begin_unified_ib(w, UnifiedEngine::Encode, signature);
  w.put(0x18);
  w.put(enc_op::kSessionInfo);
  w.put(ib.interface_version);
  w.put(hi32(ib.session_buffer));
  w.put(lo32(ib.session_buffer));
  // RENCODE_ENGINE_TYPE_ENCODE in the VCN 1.x/2.x emitter, 0 in the VCN 3.0 emitter that VCN 4 and 5 reuse.
  const bool engine_type = vcn == VcnModel::Vcn10 || vcn == VcnModel::Vcn20 || vcn == VcnModel::Vcn25;
  w.put(engine_type ? enc_op::kVcnEngineTypeEncode : 0u);
  task_and_operation(w, ib, kind == TestMessage::Create ? enc_op::kVcnInitialize : enc_op::kVcnCloseSession);
  if (!w.ok()) [[unlikely]] return false;
  return unified ? finish_unified_ib(w, wrapper) : true;
}

bool uvd_encode_test_ib(DwordWriter& w, TestMessage kind, const EncodeTestIb& ib) {
  if (ib.session_buffer == 0) [[unlikely]] return false;
  w.put(0x18);
  w.put(enc_op::kSessionInfo);
  w.put(0);
  w.put(ib.interface_version);
  w.put(hi32(ib.session_buffer));
  w.put(lo32(ib.session_buffer));
  task_and_operation(w, ib, kind == TestMessage::Create ? enc_op::kUvdEncInitialize : enc_op::kUvdEncCloseSession);
  return w.ok();
}

bool vce_test_ib(ArrayView<uint32_t> out, TestMessage kind, uint32_t handle, bool create_preencode, uint64_t feedback_address) {
  if (out.size() < kVceTestIbDwords || handle == 0 || feedback_address == 0) [[unlikely]] return false;
  ArrayView<uint32_t> ib = out.first(kVceTestIbDwords);
  for (uint32_t& word : ib) word = 0;
  DwordWriter w(ib);
  w.put(0x0C);
  w.put(kVceSession);
  w.put(handle);
  const auto feedback = [&] {
    w.put(0x14);
    w.put(kVceFeedback);
    w.put(hi32(feedback_address));
    w.put(lo32(feedback_address));
    w.put(1);   // feedback ring size
  };
  if (kind == TestMessage::Create) {
    // create (EncodeCommands part 3, the pre-GFX9 form): circular buffer 0, profile 66, level 10, picture structure restriction 1,
    // 128 x 96, luma and chroma pitch 256, aligned luma height / 8 = 12, address/array mode 0; the pre-encode offsets and mode 0.
    w.put(create_preencode ? 0x40 : 0x30);
    w.put(kVceCreate);
    const uint32_t body[] = {0, 0x42, 0x0A, 1, 0x80, 0x60, 0x100, 0x100, 0x0C, 0};
    for (const uint32_t word : body) w.put(word);
    if (create_preencode) {
      for (int i = 0; i < 4; ++i) w.put(0);
    }
    feedback();
  } else {
    feedback();
    w.put(0x08);
    w.put(kVceDestroy);
  }
  return w.ok();
}

bool jpeg_test_ib(DwordWriter& w, const JpegRingRegs& r) {
  if (r.jpeg_pitch == 0) [[unlikely]] return false;
  const uint64_t start = w.position();
  w.put(packetj(r.jpeg_pitch, 0, pj::kCondAlways, pj::kType0));
  w.put(kJpegIbTestValue);
  while (w.ok() && w.position() - start < kJpegTestIbDwords) {
    w.put(pj::kNop);
    w.put(0);
  }
  return w.ok();
}

}  // namespace hardware::amd_video
