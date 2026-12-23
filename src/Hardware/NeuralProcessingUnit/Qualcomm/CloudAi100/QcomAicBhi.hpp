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

// The first-stage image load while the card runs its primary boot loader (docs/Hardware/Qualcomm/CloudAi100.md 7.4, 5.2, 5.3): BHI (one buffer, the
// AIC100 and AIC080 SBL) and BHIe (a vector of 512 KiB segments, the AIC200 SBL). The host does not parse the image (8.3): the boot ROM authenticates it.
// The DMA memory lives only for the load: it is given back when the call returns, whatever the outcome.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_aic {

enum class BhiStatus : uint8_t {
  Ok,
  LinkDown,
  Timeout,
  Failed,      // the device reported an error (BHI_STATUS 3, or a BHIe status other than "transfer complete")
  NoMemory,
  BadImage,    // empty, or larger than the 32-bit size register can describe
};
const char* bhi_status_name(BhiStatus status);

struct BhiError {
  uint32_t status = 0;                     // the status field (31:30) the device ended with
  uint32_t errcode = 0, errdbg1 = 0, errdbg2 = 0, errdbg3 = 0;   // BHI only, read after a failure
};

// The random nonzero 30-bit session and sequence numbers of BHI_IMGTXDB and BHIE_TX/RXVECDB: an xorshift generator seeded from the clock.
class QcomAicSessionIds {
 public:
  explicit QcomAicSessionIds(uint64_t seed) : state_(seed | 1) {}
  uint32_t next();

 private:
  uint64_t state_;
};

// 7.4 step 3. `bhi_offset` is QcomAicMhi::bhi_offset(). Polls BHI_STATUS every kBhiPollIntervalUs for up to the MHI timeout; `error` is filled on
// Failed and Timeout.
[[nodiscard]] BhiStatus bhi_load(driver::IRegisterSpace& mhi, uint32_t bhi_offset, driver::ITimeSource& time, allocators::IAllocator& allocator,
                                 ConstByteView image, QcomAicSessionIds& ids, BhiError* error);

// 7.4 step 4. `bhie_offset` is QcomAicMhi::bhie_offset(); `segment_bytes` the family's (512 KiB).
[[nodiscard]] BhiStatus bhie_load(driver::IRegisterSpace& mhi, uint32_t bhie_offset, driver::ITimeSource& time, allocators::IAllocator& allocator,
                                  ConstByteView image, uint32_t segment_bytes, QcomAicSessionIds& ids, BhiError* error);

// Segments of a BHIe image of `bytes`: ceil(bytes / segment_bytes); 0 for an empty image.
constexpr uint64_t bhie_segment_count(uint64_t bytes, uint32_t segment_bytes) {
  return segment_bytes == 0 ? 0 : bytes / segment_bytes + (bytes % segment_bytes != 0);
}

// The MHI RAM dump through the BHIe receive vector (8.6). qaic configures none, and no source gives a dump size for these cards (gap G-RDDM), so
// it is off unless the owner asks for a size. The receive registers are cleared at mapping time (QcomAicMhi::map with `rddm`); prepare() allocates
// the segments and the vector table once; program() hands them to the device before every power-up (a reset loses them); collect() waits for the
// device to have written the dump after it entered RDDM, and copies it into a dump sink.
class QcomAicRddm {
 public:
  static constexpr uint64_t kPollIntervalUs = 2'000;        // 8.6 steps 4 and 5
  static constexpr uint64_t kForceTimeoutUs = 200'000;      // 8.6 step 4

  QcomAicRddm(allocators::IAllocator& allocator, uint64_t bytes, uint32_t segment_bytes) : allocator_(allocator), bytes_(bytes),
      segment_bytes_(segment_bytes), segments_(allocator) {}
  QcomAicRddm(const QcomAicRddm&) = delete;
  QcomAicRddm& operator=(const QcomAicRddm&) = delete;

  bool enabled() const { return bytes_ != 0 && segment_bytes_ != 0; }
  uint64_t bytes() const { return bytes_; }
  // 8.6 step 2. NoMemory (nothing kept) or BadImage (a size the 32-bit table length cannot describe). Ok at once when already prepared.
  [[nodiscard]] BhiStatus prepare();
  bool prepared() const { return table_.valid(); }
  // 8.6 step 3: RXVECADDR high and low, RXVECSIZE, then a new sequence number into RXVECDB.
  void program(driver::IRegisterSpace& mhi, uint32_t bhie_offset, QcomAicSessionIds& ids);
  // 8.6 step 5: RXVECSTATUS polled every 2 ms for up to the MHI timeout, counting only this program()'s sequence number. Ok: the dump was written
  // and handed to `sink` (begin, the segments in order, end); Failed: the device reported an error (or the sink refused it).
  [[nodiscard]] BhiStatus collect(driver::IRegisterSpace& mhi, uint32_t bhie_offset, driver::ITimeSource& time, IQcomAicDumpSink& sink);
  void release();

 private:
  allocators::IAllocator& allocator_;
  const uint64_t bytes_;
  const uint32_t segment_bytes_;
  List<driver::DmaBuffer> segments_;
  driver::DmaBuffer table_;
  uint32_t sequence_ = 0;
};

}  // namespace hardware::qcom_aic
