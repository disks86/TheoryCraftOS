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
// The per-context submission queue of KGSL's hardware-scheduling mode and the ISSUE_CMD message written into it
// (docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 9.3 and 9.5).
//
// A context queue is a 4 KiB buffer in the GMU's non-cached window: a 12-dword header (version, start address, size, the two timestamps the
// GMU has consumed, read and write index, hardware-fence buffer address and size, three unused dwords) and a circular data area of 1012 dwords
// right after it. The host is the only writer of messages and of the write index; the GMU consumes them and moves the read index. Every shared
// dword is one atomic 32-bit access, cleaned or invalidated around the access; the read index is untrusted (Corrupt when out of range).
//
// One queue belongs to one context. It is not locked: the context's submitter serializes writes.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

// One indirect buffer: GPU address and size in dwords.
struct HwschedIb {
  uint64_t address = 0;
  uint32_t dwords = 0;
};

// ISSUE_CMD flags (Hfi.md 9.5).
enum IssueCmdFlag : uint32_t {
  kIssueProfiling = 1u << 4, kIssueEndOfFrame = 1u << 8, kIssueIndirect = 1u << 9, kIssueRecurringStart = 1u << 18,
  kIssueRecurringStop = 1u << 19, kIssueNop = 1u << 20,
};
inline constexpr uint32_t kIssueCmdMaxDwords = 256;                       // 1 KiB, the HFI message limit
inline constexpr uint32_t kIssueCmdFixedDwords = 8;                       // header and dwords 1-7
inline constexpr uint32_t kIssueCmdMaxInlineIbs = (1024 - 32) / 12;       // 82
inline constexpr uint32_t kBigIbMaxIbs = 2000;

struct IssueCmd {
  uint32_t context = 0;
  uint32_t flags = 0;                  // IssueCmdFlag bits and the caller's notify flag; kIssueIndirect is set by the builder when needed
  uint32_t timestamp = 0;
  uint64_t profile_address = 0;        // with kIssueProfiling
  ArrayView<const HwschedIb> ibs;
  uint32_t big_ib_list = 0;            // GMU address of the big-IB list, used when the IBs do not fit inline
};
// The whole message, header first (id 130, the unpadded length, `sequence` from the submission counter, not the HFI command counter). Up to 82
// IBs are written inline; more set kIssueIndirect, dword 7 = big_ib_list and no inline IBs (the caller writes the list with write_big_ib_list()).
// False: more than 2000 IBs, an indirect submission without a list address, a profiling flag without an address, or `out` too small.
[[nodiscard]] bool build_issue_cmd(const IssueCmd& command, uint32_t sequence, ArrayView<uint32_t> out, uint32_t* dwords);
// The big-IB list: 3 dwords per IB (address low, high, size). False when `memory` cannot hold them or there are more than 2000.
[[nodiscard]] bool write_big_ib_list(ByteView memory, ArrayView<const HwschedIb> ibs);
// The HOST2GMU_INTR_SET bit that rings the GMU after a write: 2 + q, q = the ring level (with preemption), 1 for LPAC, else 0; 5 higher while
// the context has a sync object the GMU has not consumed. False for q > 4 (the bit would leave the doorbell field).
[[nodiscard]] bool submission_doorbell(uint32_t q, bool pending_sync_object, uint32_t* bit);

class AdrenoGmuContextQueue {
 public:
  static constexpr uint32_t kBytes = 4096;
  static constexpr uint32_t kHeaderDwords = 12;
  static constexpr uint32_t kDataDwords = kBytes / 4 - kHeaderDwords;   // 1012
  static constexpr uint32_t kPadding = 0xfafafafa;
  enum HeaderField : uint32_t {
    kVersion = 0, kStartAddress = 1, kSizeDwords = 2, kHwFenceTimestamp = 3, kSyncObjectTimestamp = 4, kReadIndex = 5, kWriteIndex = 6,
    kHwFenceBuffer = 7, kHwFenceBytes = 8,
  };
  enum class Status : uint8_t {
    Ok,
    NotReady,    // init() was not called
    Full,        // not enough room (one 4-dword slot always stays free)
    TooLarge,    // longer than 1 KiB, or empty
    Corrupt,     // the read index in the shared memory is out of range
  };

  // Lays out the header in `memory` (the host view of the 4 KiB queue, 4-byte aligned) at GMU address `gmu_address`.
  [[nodiscard]] bool init(ByteView memory, uint32_t gmu_address, uint32_t hw_fence_buffer = 0, uint32_t hw_fence_bytes = 0);
  bool ready() const { return !memory_.empty(); }
  uint32_t gmu_address() const { return gmu_address_; }
  // Writes one message, padded with 0xfafafafa to a multiple of 4 dwords, then publishes the write index.
  [[nodiscard]] Status write(ArrayView<const uint32_t> message);
  // Free data dwords as the host sees them now.
  [[nodiscard]] Status free_dwords(uint32_t* out) const;
  uint32_t field(HeaderField field) const;
  uint32_t data_word(uint32_t index) const;   // tests and diagnostics

 private:
  uint32_t load(uint32_t byte_offset) const;
  void store(uint32_t byte_offset, uint32_t value);

  ByteView memory_;
  uint32_t gmu_address_ = 0;
};

}  // namespace hardware::adreno_gmu
