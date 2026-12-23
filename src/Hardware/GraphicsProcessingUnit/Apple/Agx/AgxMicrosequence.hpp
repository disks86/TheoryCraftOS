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

// Microsequences (Agx.md 10.11; Agx.Firmware.md 3): the byte arrays of operations every Run command points to, and the attachment hints
// they carry (10.2, 17.4).
//
// AgxMicrosequenceBuilder appends operations in place (a fixed inline buffer large enough for the longest sequence the driver emits: a
// Start, two Timestamps, a wait, a Finalize and RetireStamp), each a zeroed structure of the selected combination's layout written through
// AgxFwView, so a field that the combination lacks is an error instead of a stray write. offset_to() gives the negative byte offset back
// to an earlier operation that the Finalize operations hold (the restart branch). copy_to() writes the finished bytes into the private-heap
// allocation the command names.
//
// agx_walk_microsequence() is the decoder: it walks a sequence by the opcodes of the operations this driver emits, checks each one fits,
// and stops at the end operation RetireStamp. Opcodes the document names without a layout (among them the other two end operations, 0x2b
// and 0x2c) are refused, so the walker only ever accepts what it can size.
//
// Not thread-safe: one builder per command being built.
#pragma once
#include <stdint.h>
#include "AgxFirmwareStruct.hpp"
#include "AgxStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

namespace microseq {
// Opcodes (the header's low 6 bits, 10.11).
inline constexpr uint32_t kOpWaitForIdle = 0x01, kOpWaitForIdle2 = 0x02, kOpDoorbell = 0x03, kOpRetireStamp = 0x18, kOpTimestamp = 0x19,
                          kOpStartVertex = 0x22, kOpFinalizeVertex = 0x23, kOpStartFragment = 0x24, kOpFinalizeFragment = 0x25,
                          kOpStartCompute = 0x29, kOpFinalizeCompute = 0x2a, kOpComplete = 0x2b, kOpAbort = 0x2c;
inline constexpr uint32_t kOpcodeMask = 0x3f;

// The pipe masks WaitForIdle carries in header bits 8 and up.
enum class Pipe : uint8_t { Vertex, Fragment, Compute };
constexpr uint32_t pipe_mask(Pipe pipe) {
  constexpr uint32_t kMasks[3] = {0x1, 0x100, 0x8000};
  return kMasks[static_cast<uint8_t>(pipe)];
}
// Headers of the operations the driver emits.
constexpr uint32_t wait_for_idle_header(Pipe pipe) { return kOpWaitForIdle | pipe_mask(pipe) << 8; }   // 0x101, 0x1_0001, 0x80_0001
inline constexpr uint32_t kWaitForIdle2Header = kOpWaitForIdle2;
constexpr uint32_t timestamp_header(bool start) { return kOpTimestamp | (start ? 1u << 31 : 0u); }
inline constexpr uint32_t kRetireStampHeader = kOpRetireStamp | 0x40000000u;

// Room for the longest sequence: StartFragment (0x1b4 on G14X), two Timestamps (0x3c), a wait (4), FinalizeFragment (0xb4) and
// RetireStamp (4) need 0x2f0 bytes.
inline constexpr uint32_t kMaxBytes = 0x400;

// Attachments (10.2, 17.4): at most 16 per command; each a 24-byte drm_asahi_attachment {pointer u64, size u64, pad u32, flags u32}.
inline constexpr uint32_t kMaxAttachments = 16;
inline constexpr uint32_t kUserAttachmentBytes = 24;
inline constexpr uint32_t kAttachmentUnkC = 0x17;
inline constexpr uint32_t kAttachmentUnkE = 1;   // see the status file: the meaning (a size exponent?) is unknown; the reference writes 1
}  // namespace microseq

// One attachment as the firmware gets it (Agx.Firmware.md 3.1, 13.1).
struct AgxAttachment {
  uint64_t address = 0;
  uint32_t cache_lines = 0;   // the user's byte size in 128-byte lines, rounded up
};

// The attachments of the last SET_*_ATTACHMENTS command before a render or compute command.
struct AgxAttachments {
  AgxAttachment list[microseq::kMaxAttachments];
  uint32_t count = 0;
};

// Decodes a SET_VERTEX/FRAGMENT/COMPUTE_ATTACHMENTS payload: size / 24 attachments (a remainder shorter than one is ignored). Invalid for
// more than 16, a nonzero pad or flags field, or a size whose line count does not fit 32 bits.
[[nodiscard]] Status agx_decode_attachments(ConstByteView payload, AgxAttachments* out);
// Writes an Attachments structure (Agx.Firmware.md 3.2): the list, unk_c 0x17, unk_e 1, and the count.
void agx_write_attachments(AgxFwView& attachments, const AgxAttachments& list);

class AgxMicrosequenceBuilder {
 public:
  explicit AgxMicrosequenceBuilder(fw::Combination combination) : combination_(combination) {}

  // Appends a zeroed operation S and returns a view of it. `offset` receives its byte offset in the sequence. A sequence that would pass
  // kMaxBytes fails the builder (and the returned view).
  template <class S>
  AgxFwView add(uint32_t* offset = nullptr) {
    const uint32_t bytes = S::kLayout.bytes(combination_);
    if (failed_ || bytes == 0 || bytes > microseq::kMaxBytes - size_) [[unlikely]] {
      failed_ = true;
      return AgxFwView(ByteView(), S::kLayout, combination_);   // empty: failed
    }
    if (offset != nullptr) *offset = size_;
    ByteView op(bytes_ + size_, bytes);
    op.fill(0);
    size_ += bytes;
    return AgxFwView(op, S::kLayout, combination_);
  }
  // Folds a view returned by add() back in: a failed field write fails the sequence.
  void absorb(const AgxFwView& op) { failed_ = failed_ || !op.ok(); }
  // The restart branch: the byte offset from the end of the sequence so far (where the next operation goes) back to `target`.
  int32_t offset_to(uint32_t target) const { return static_cast<int32_t>(target) - static_cast<int32_t>(size_); }

  bool ok() const { return !failed_; }
  uint32_t size() const { return size_; }
  fw::Combination combination() const { return combination_; }
  ConstByteView bytes() const { return ConstByteView(bytes_, size_); }
  // Copies the sequence into `out` (at least size() bytes). Invalid for a failed builder or a short target.
  [[nodiscard]] Status copy_to(ByteView out) const;

 private:
  fw::Combination combination_;
  uint32_t size_ = 0;
  bool failed_ = false;
  alignas(8) uint8_t bytes_[microseq::kMaxBytes] = {};
};

// One operation found by the walker.
struct AgxMicrosequenceOp {
  uint32_t offset = 0;
  uint32_t header = 0;
  uint32_t opcode = 0;
  uint32_t bytes = 0;
};

// The size of operation `opcode` in `combination`, 0 for an opcode this driver does not emit (no layout in the document).
uint32_t agx_microsequence_op_bytes(uint32_t opcode, fw::Combination combination);

// Walks `sequence`: calls `visit(op)` for each operation up to and including the end operation. Invalid for an opcode without a layout,
// an operation running past the end, or no end operation; the visitor has seen the operations before the bad one.
template <class Visit>
[[nodiscard]] Status agx_walk_microsequence(ConstByteView sequence, fw::Combination combination, Visit&& visit) {
  uint64_t at = 0;
  while (at < sequence.size()) {
    if (sequence.size() - at < 4) [[unlikely]] return Status::Invalid;
    const uint32_t header = uint32_t{sequence[at]} | uint32_t{sequence[at + 1]} << 8 | uint32_t{sequence[at + 2]} << 16 |
                            uint32_t{sequence[at + 3]} << 24;
    const uint32_t opcode = header & microseq::kOpcodeMask;
    const uint32_t bytes = agx_microsequence_op_bytes(opcode, combination);
    if (bytes == 0 || bytes > sequence.size() - at) [[unlikely]] return Status::Invalid;
    visit(AgxMicrosequenceOp{static_cast<uint32_t>(at), header, opcode, bytes});
    at += bytes;
    // (Complete 0x2b and Abort 0x2c also end a sequence, but have no layout: they were refused above.)
    if (opcode == microseq::kOpRetireStamp) return Status::Ok;
  }
  return Status::Invalid;   // no end operation
}

}  // namespace hardware::agx
