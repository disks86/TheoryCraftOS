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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Context.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;
namespace ci = context_image;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
static_assert(golden::kGoldenDwords * 4u <= kGoldenBufferBytes - 4096u, "the golden buffer and its prefetch page fit two pages");
static_assert(ci::kRegRvsync == 0x58 && ci::kRegRbsync == 0x59, "10.6: the mailboxes in the image");
static_assert(ci::kRegIaVerticesCount == 0x30 && ci::kRegPsDepthCount == 0x48, "the statistics counters");

constexpr uint16_t kCounterDwords[kContextCounters] = {
    ci::kRegIaVerticesCount,  ci::kRegIaPrimitivesCount, ci::kRegVsInvocationCount, ci::kRegGsInvocationCount,
    ci::kRegSoNumPrimsWritten, ci::kRegSoPrimStorageNeeded, ci::kRegGsPrimitivesCount, ci::kRegClInvocationCount,
    ci::kRegClPrimitivesCount, ci::kRegPsInvocationCount, ci::kRegPsDepthCount,
};

}  // namespace

MemStatus build_golden_state(ArrayView<uint32_t> buffer, uint64_t ggtt) {
  if (buffer.size() < kGoldenBufferBytes / 4 || (ggtt & 0xFFFu) != 0 || ggtt > k4G - kGoldenBufferBytes) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  buffer.fill(0);
  if (!buffer.copy_from(ArrayView<const uint32_t>(golden::kGoldenState, golden::kGoldenDwords))) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t offset : golden::kGoldenRelocations) {
    // Each relocated dword is an offset inside the buffer (plus a modify-enable bit 0): with the end of the buffer below 4 GiB the sum
    // cannot carry out of 32 bits.
    buffer[offset / 4] = static_cast<uint32_t>(buffer[offset / 4] + ggtt);
  }
  return MemStatus::Ok;
}

bool context_range_restored(const ci::Range& range, bool restore_inhibit, bool per_process_gtt) {
  if (restore_inhibit) return (range.flags & ci::kRestoredWhenInhibited) != 0;
  return (range.flags & (per_process_gtt ? ci::kRestoredPpgtt : ci::kRestoredNoPpgtt)) != 0;
}

bool context_range_saved(const ci::Range& range, bool per_process_gtt) {
  return (range.flags & (per_process_gtt ? ci::kSavedPpgtt : ci::kSavedNoPpgtt)) != 0;
}

const ci::Range* context_range_of(uint32_t dword) {
  for (const ci::Range& r : ci::kRegisterContext) {
    if (dword >= r.first && dword - r.first < r.count) return &r;
  }
  return nullptr;
}

bool IntelGen6ContextImage::valid() const {
  const uint64_t minimum = ppgtt_ ? uint64_t{image_layout::kPpgttPages} * image_layout::kPage : image_layout::kPage;
  return image_.size() >= minimum && image_.size() % image_layout::kPage == 0;
}

bool IntelGen6ContextImage::dword(uint32_t index, uint32_t* value) const {
  if (!valid() || index >= image_layout::kRegisterContextDwords) [[unlikely]] return false;
  *value = words()[index];
  return true;
}

bool IntelGen6ContextImage::range(const ci::Range& r, ArrayView<const uint32_t>* out) const {
  if (!valid() || r.count == 0 || r.first >= image_layout::kRegisterContextDwords ||
      r.count > image_layout::kRegisterContextDwords - r.first) [[unlikely]] {
    return false;
  }
  *out = words().subview(r.first, r.count);
  return true;
}

bool IntelGen6ContextImage::counter(ContextCounter c, uint64_t* value) const {
  const uint32_t index = static_cast<uint32_t>(c);
  if (!valid() || index >= kContextCounters) [[unlikely]] return false;
  const ArrayView<uint32_t> w = words();
  const uint32_t at = kCounterDwords[index];
  *value = uint64_t{w[at]} | (uint64_t{w[at + 1u]} << 32);
  return true;
}

MemStatus IntelGen6ContextImage::pipelined(const ci::Range& r, ArrayView<const uint32_t>* out) const {
  if (!ppgtt_) [[unlikely]] return MemStatus::Unsupported;
  if (!valid() || r.count == 0 || r.first >= image_layout::kPipelinedDwords || r.count > image_layout::kPipelinedDwords - r.first) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  *out = words().subview(uint64_t{image_layout::kPipelinedPage} * image_layout::kPage / 4u + r.first, r.count);
  return MemStatus::Ok;
}

MemStatus IntelGen6ContextImage::status_page(ArrayView<const uint32_t>* out) const {
  if (!ppgtt_) [[unlikely]] return MemStatus::Unsupported;
  if (!valid()) [[unlikely]] return MemStatus::BadArgument;
  *out = words().subview(uint64_t{image_layout::kStatusPage} * image_layout::kPage / 4u, image_layout::kPage / 4u);
  return MemStatus::Ok;
}

bool IntelGen6ContextImage::mailboxes(uint32_t* rvsync, uint32_t* rbsync) const {
  if (!valid()) [[unlikely]] return false;
  *rvsync = words()[ci::kRegRvsync];
  *rbsync = words()[ci::kRegRbsync];
  return true;
}

bool IntelGen6ContextImage::clear_mailboxes() {
  if (!valid()) [[unlikely]] return false;
  words()[ci::kRegRvsync] = 0;
  words()[ci::kRegRbsync] = 0;
  return true;
}

}  // namespace hardware::intel_gen6
