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

#include "AgxMicrosequence.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace M = fw::microseq;

Status agx_decode_attachments(ConstByteView payload, AgxAttachments* out) {
  *out = AgxAttachments();
  const uint64_t count = payload.size() / microseq::kUserAttachmentBytes;
  if (count > microseq::kMaxAttachments) [[unlikely]] return Status::Invalid;
  ByteReader r(payload);
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t pointer = r.le64();
    const uint64_t size = r.le64();
    const uint32_t pad = r.le32();
    const uint32_t flags = r.le32();
    if (!r.ok() || pad != 0 || flags != 0) [[unlikely]] return Status::Invalid;
    // (size + 127) >> 7 without overflow, and it must fit the firmware's u32.
    const uint64_t lines = size / 128 + (size % 128 != 0);
    if (lines > 0xFFFFFFFFull) [[unlikely]] return Status::Invalid;
    out->list[i] = AgxAttachment{pointer, static_cast<uint32_t>(lines)};
  }
  out->count = static_cast<uint32_t>(count);
  return Status::Ok;
}

void agx_write_attachments(AgxFwView& attachments, const AgxAttachments& list) {
  const uint32_t count = list.count < microseq::kMaxAttachments ? list.count : microseq::kMaxAttachments;
  for (uint32_t i = 0; i < count; ++i) {
    AgxFwView entry = attachments.sub<M::Attachment>(M::Attachments::list, i);
    entry.set(M::Attachment::address, list.list[i].address);
    entry.set(M::Attachment::size, list.list[i].cache_lines);
    entry.set(M::Attachment::unk_c, microseq::kAttachmentUnkC);
    entry.set(M::Attachment::unk_e, microseq::kAttachmentUnkE);
    attachments.absorb(entry);
  }
  attachments.set(M::Attachments::count, count);
}

Status AgxMicrosequenceBuilder::copy_to(ByteView out) const {
  ByteView target;
  if (failed_ || size_ == 0 || !out.try_subview(0, size_, &target) || !target.copy_from(bytes())) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

uint32_t agx_microsequence_op_bytes(uint32_t opcode, fw::Combination combination) {
  switch (opcode) {
    case microseq::kOpWaitForIdle: return M::WaitForIdle::kLayout.bytes(combination);
    case microseq::kOpWaitForIdle2: return M::WaitForIdle2::kLayout.bytes(combination);
    case microseq::kOpRetireStamp: return M::RetireStamp::kLayout.bytes(combination);
    case microseq::kOpTimestamp: return M::Timestamp::kLayout.bytes(combination);
    case microseq::kOpStartVertex: return M::StartVertex::kLayout.bytes(combination);
    case microseq::kOpFinalizeVertex: return M::FinalizeVertex::kLayout.bytes(combination);
    case microseq::kOpStartFragment: return M::StartFragment::kLayout.bytes(combination);
    case microseq::kOpFinalizeFragment: return M::FinalizeFragment::kLayout.bytes(combination);
    case microseq::kOpStartCompute: return M::StartCompute::kLayout.bytes(combination);
    case microseq::kOpFinalizeCompute: return M::FinalizeCompute::kLayout.bytes(combination);
    default: return 0;
  }
}

}  // namespace hardware::agx
