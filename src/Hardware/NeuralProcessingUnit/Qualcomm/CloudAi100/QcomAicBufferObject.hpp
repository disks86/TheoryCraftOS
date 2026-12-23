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

// A buffer object (docs/Hardware/Qualcomm/CloudAi100.md 9.2): host memory that DBC requests copy to or from the card. Its size is rounded up to whole
// pages; it is built from the largest blocks the allocator gives (a power of two up to kMaxBlockBytes, halved on failure down to one page), so it is
// a scatter-gather list of contiguous blocks and each block is one DMA segment. The CPU reaches it through write()/read() across the segments.
//
// The memory part is set once by allocate() and never changes; the slicing and submission state is QcomAicDataPath's, under its lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDbcFormat.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_aic {

class QcomAicDataPath;

class QcomAicBufferObject {
 public:
  static constexpr uint64_t kPageBytes = dbc::kPageBytes;
  static constexpr uint64_t kMaxBlockBytes = 4ull << 20;   // the largest block tried (one request moves at most this much)

  QcomAicBufferObject(allocators::IAllocator& allocator, uint32_t client);
  QcomAicBufferObject(const QcomAicBufferObject&) = delete;
  QcomAicBufferObject& operator=(const QcomAicBufferObject&) = delete;

  // Page-rounded, 0 refused (and a size whose rounding would wrap). On failure nothing stays allocated.
  [[nodiscard]] bool allocate(uint64_t bytes);
  uint64_t size() const { return size_; }
  uint32_t client() const { return client_; }
  ArrayView<const dbc::Segment> segments() const { return segments_.view(); }

  // CPU access, false (nothing copied) when [offset, offset + bytes) is not inside.
  [[nodiscard]] bool write(uint64_t offset, ConstByteView data);
  [[nodiscard]] bool read(uint64_t offset, ByteView out) const;
  // Cache maintenance over every block: before the device reads or writes, and before the CPU reads what the device wrote (9.2).
  void clean() const;
  void invalidate() const;

 private:
  friend class QcomAicDataPath;
  enum class Abort : uint8_t { None, Released, Ssr, Offline };
  struct SliceInfo {
    uint32_t first = 0, count = 0;   // its requests in requests_
    uint64_t offset = 0, size = 0;
  };

  template <typename Visit>
  [[nodiscard]] bool walk(uint64_t offset, uint64_t bytes, Visit visit) const;

  allocators::IAllocator& allocator_;
  const uint32_t client_;
  uint64_t size_ = 0;
  List<driver::DmaBuffer> blocks_;
  List<dbc::Segment> segments_;

  // --- QcomAicDataPath's (under its mutex)
  bool sliced_ = false;
  uint8_t dbc_ = 0;
  dbc::Direction direction_ = dbc::Direction::None;
  List<dbc::Request> requests_;
  List<SliceInfo> slices_;
  bool queued_ = false;
  bool completed_ = false;        // the last submission completed (cleared by the next)
  bool failed_ = false;           // a response of the last submission carried a nonzero status (16.3)
  Abort abort_ = Abort::None;     // why the last submission was abandoned
  uint16_t req_id_ = 0;
  uint32_t responses_left_ = 0;
  uint16_t last_status_ = 0;
  // 17 PERF_STATS
  uint32_t queue_level_before_ = 0, elements_submitted_ = 0;
  uint64_t entry_us_ = 0, queued_us_ = 0, done_us_ = 0;
};

}  // namespace hardware::qcom_aic
