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

// The kernel binary of docs/Hardware/Intel/ExecutionUnitIsa.md section 10 (checklist item J2).
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuKernelImage.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint64_t kLimit = UINT32_MAX;

uint64_t round_up(uint64_t v, uint64_t align) { return (v + align - 1) & ~(align - 1); }

}  // namespace

const char* kernel_image_status_name(KernelImageStatus status) {
  switch (status) {
    case KernelImageStatus::Ok: return "ok";
    case KernelImageStatus::BadKernel: return "bad kernel";
    case KernelImageStatus::DuplicateEntry: return "duplicate entry";
    case KernelImageStatus::Finished: return "finished";
    case KernelImageStatus::TooLarge: return "too large";
    case KernelImageStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

KernelImageStatus KernelImage::add(uint32_t entry_id, ArrayView<const uint64_t> qwords, ArrayView<const Relocation> relocations) {
  if (finished_) [[unlikely]]
    return KernelImageStatus::Finished;
  if (qwords.empty() || (qwords.size() % 2) != 0) [[unlikely]]
    return KernelImageStatus::BadKernel;
  for (const KernelEntry& e : entries_.view())
    if (e.id == entry_id) [[unlikely]]
      return KernelImageStatus::DuplicateEntry;
  if (qwords.size() > kLimit / 8) [[unlikely]]
    return KernelImageStatus::TooLarge;
  const uint64_t kernel_bytes = qwords.size() * 8;
  for (const Relocation& r : relocations)
    if (r.offset > kernel_bytes - 4 || (r.offset % 4) != 0) [[unlikely]]
      return KernelImageStatus::BadKernel;
  const uint64_t start = round_up(bytes_.size(), kKernelStartAlignment);
  if (start > kLimit - kernel_bytes) [[unlikely]]
    return KernelImageStatus::TooLarge;
  const uint64_t old_size = bytes_.size();
  const uint64_t old_relocations = relocations_.count();
  bool ok = bytes_.put_zeros(start - old_size);
  for (uint64_t i = 0; ok && i < qwords.size(); ++i) {
    const uint64_t q = qwords[i];
    ok = bytes_.put32(static_cast<uint32_t>(q)) && bytes_.put32(static_cast<uint32_t>(q >> 32));
  }
  for (const Relocation& r : relocations) {
    if (!ok) break;
    ok = relocations_.push_back(Relocation{r.id, static_cast<uint32_t>(start) + r.offset});
  }
  if (ok) ok = entries_.push_back(KernelEntry{entry_id, static_cast<uint32_t>(start), static_cast<uint32_t>(kernel_bytes)});
  if (!ok) [[unlikely]] {
    bytes_.truncate(old_size);
    (void)relocations_.resize(old_relocations);
    return KernelImageStatus::OutOfMemory;
  }
  code_bytes_ = static_cast<uint32_t>(start + kernel_bytes);
  return KernelImageStatus::Ok;
}

KernelImageStatus KernelImage::finish(uint32_t prefetch_padding) {
  if (finished_) [[unlikely]]
    return KernelImageStatus::Finished;
  const uint64_t end = round_up(uint64_t(code_bytes_) + prefetch_padding, kKernelStartAlignment);
  if (end > kLimit) [[unlikely]]
    return KernelImageStatus::TooLarge;
  if (!bytes_.put_zeros(end - bytes_.size())) [[unlikely]]
    return KernelImageStatus::OutOfMemory;
  finished_ = true;
  return KernelImageStatus::Ok;
}

Optional<KernelEntry> KernelImage::entry(uint32_t entry_id) const {
  for (const KernelEntry& e : entries_.view())
    if (e.id == entry_id) return e;
  return {};
}

uint32_t KernelImage::patch(ByteView image, uint32_t id, uint32_t value) const {
  if (image.size() < bytes_.size()) [[unlikely]]
    return 0;
  uint32_t patched = 0;
  for (const Relocation& r : relocations_.view()) {
    if (r.id != id) continue;
    ByteView at = image.subview(r.offset, 4);
    for (uint32_t b = 0; b < 4; ++b) at[b] = static_cast<uint8_t>(value >> (8 * b));
    ++patched;
  }
  return patched;
}

}  // namespace hardware::intel_eu
