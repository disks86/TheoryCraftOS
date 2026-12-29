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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVgpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kDmaLimit = uint64_t{1} << 39;   // 1.3: the GPU addresses 39 bits
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kDescriptorValid = 1;            // 10.1: bit 0

constexpr bool page_aligned(uint64_t v) { return (v & (kPage - 1)) == 0; }

}  // namespace

bool IntelSklVgpuInfo::owns(uint64_t address, uint64_t bytes) const {
  if (bytes == 0) [[unlikely]] return false;
  const auto inside = [&](uint64_t base, uint64_t size) { return address >= base && address - base < size && bytes <= size - (address - base); };
  return inside(mappable_base, mappable_bytes) || inside(hidden_base, hidden_bytes);
}

bool is_gvt_guest(driver::IRegisterSpace& bar0) {
  if (bar0.length() < uint64_t{pvinfo::kPage} + pvinfo::kPageBytes) [[unlikely]] return false;
  const uint64_t magic = bar0.read64_split(pvinfo::kPage);
  // The version is two 16-bit fields in one dword (major low, minor high); read as the dword the host emulates.
  const uint16_t major = static_cast<uint16_t>(bar0.read32(pvinfo::kPage + pvinfo::kVersionMajor));
  return magic == pvinfo::kMagic && major >= 1;
}

MemStatus read_vgpu_info(driver::IRegisterSpace& bar0, IntelSklVgpuInfo* out) {
  if (!out || bar0.length() < uint64_t{pvinfo::kPage} + pvinfo::kPageBytes) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t low = bar0.read32(pvinfo::kPage);
  const uint32_t high = bar0.read32(pvinfo::kPage + 4);
  if (low == kAllOnes && high == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((uint64_t{high} << 32 | low) != pvinfo::kMagic) return MemStatus::NotReady;
  IntelSklVgpuInfo info;
  const uint32_t version = bar0.read32(pvinfo::kPage + pvinfo::kVersionMajor);
  info.major = static_cast<uint16_t>(version);
  if (info.major < 1) return MemStatus::NotReady;
  info.minor = static_cast<uint16_t>(version >> 16);
  info.instance_id = bar0.read32(pvinfo::kPage + pvinfo::kInstanceId);
  info.capabilities = bar0.read32(pvinfo::kPage + pvinfo::kCapabilities);
  info.mappable_base = bar0.read32(pvinfo::kPage + pvinfo::kMappableBase);
  info.mappable_bytes = bar0.read32(pvinfo::kPage + pvinfo::kMappableSize);
  info.hidden_base = bar0.read32(pvinfo::kPage + pvinfo::kHiddenBase);
  info.hidden_bytes = bar0.read32(pvinfo::kPage + pvinfo::kHiddenSize);
  info.fences = bar0.read32(pvinfo::kPage + pvinfo::kFenceCount);
  *out = info;
  return MemStatus::Ok;
}

const char* vgpu_refusal_text(VgpuRefusal refusal) {
  switch (refusal) {
    case VgpuRefusal::None: return "GVT-g vGPU";
    case VgpuRefusal::NoFullPpgtt: return "GVT-g vGPU without full PPGTT";
    case VgpuRefusal::NoCsbEmulation: return "GVT-g vGPU without status-buffer emulation";
    case VgpuRefusal::NoMappable: return "GVT-g vGPU: mappable GGTT range outside the aperture";
    case VgpuRefusal::NoHidden: return "GVT-g vGPU: non-mappable GGTT range outside the GGTT";
  }
  return "GVT-g vGPU";
}

VgpuRefusal check_vgpu_caps(const IntelSklVgpuInfo& info) {
  if (!info.full_ppgtt()) [[unlikely]] return VgpuRefusal::NoFullPpgtt;
  if (!info.csb_emulation()) [[unlikely]] return VgpuRefusal::NoCsbEmulation;
  return VgpuRefusal::None;
}

// The fields are 32 bits wide and kept in 64-bit values, so base + size cannot wrap.
VgpuRefusal check_vgpu_ranges(const IntelSklVgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes) {
  const bool mappable_ok = info.mappable_bytes != 0 && page_aligned(info.mappable_base | info.mappable_bytes) &&
                           info.mappable_end() <= aperture_bytes && aperture_bytes <= ggtt_bytes;
  if (!mappable_ok) [[unlikely]] return VgpuRefusal::NoMappable;
  const bool hidden_ok = info.hidden_bytes != 0 && page_aligned(info.hidden_base | info.hidden_bytes) && info.hidden_base >= aperture_bytes &&
                         info.hidden_end() <= ggtt_bytes;
  if (!hidden_ok) [[unlikely]] return VgpuRefusal::NoHidden;
  return VgpuRefusal::None;
}

uint32_t balloon_spans(const IntelSklVgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes, ArrayView<VgpuSpan> out) {
  const VgpuSpan all[kMaxBalloonSpans] = {
      {0, info.mappable_base},
      {info.mappable_end(), aperture_bytes - info.mappable_end()},
      {aperture_bytes, info.hidden_base - aperture_bytes},
      {info.hidden_end(), ggtt_bytes - info.hidden_end()},
  };
  uint32_t needed = 0;
  for (const VgpuSpan& s : all) needed += s.bytes != 0;
  if (out.size() < needed) [[unlikely]] return 0;
  uint32_t n = 0;
  for (const VgpuSpan& s : all) {
    if (s.bytes == 0) continue;
    out[n++] = s;
  }
  return n;
}

MemStatus balloon_ggtt(intel_mem::IntelMemGgtt& ggtt, ArrayView<const VgpuSpan> spans) {
  // IntelMemGgtt reserves [0, 8 KiB) and the last entry itself (initialize): the spans start above and end below them.
  const uint64_t low = 2 * kPage;
  const uint64_t space = ggtt.address_space();
  if (space <= low + kPage) [[unlikely]] return MemStatus::NotReady;
  const uint64_t high = space - kPage;
  for (const VgpuSpan& s : spans) {
    if (s.bytes == 0 || s.start >= space || s.bytes > space - s.start) [[unlikely]] return MemStatus::BadArgument;
    const uint64_t from = s.start > low ? s.start : low;
    const uint64_t end = s.start + s.bytes;
    const uint64_t to = end < high ? end : high;
    if (from >= to) continue;   // the span lies entirely in what IntelMemGgtt keeps
    const MemStatus st = ggtt.reserve(from, to - from);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

uint32_t vgpu_fence_count(const IntelSklVgpuInfo& info, const IntelSklIdentity& identity) {
  const uint32_t device = intel_mem::fence_count(identity.mem_device());
  return info.fences < device ? info.fences : device;
}

IntelSklGuestPolicy native_policy() { return IntelSklGuestPolicy{}; }

IntelSklGuestPolicy vgpu_policy(const IntelSklVgpuInfo& info) {
  IntelSklGuestPolicy p;
  p.forcewake = false;
  p.rc6 = false;
  p.semaphores = false;
  p.preemption = false;
  p.time_slicing = false;
  p.pages_64k = info.huge_pages();
  return p;
}

void apply_vgpu_facts(const IntelSklVgpuInfo& info, const IntelSklIdentity& identity, intel_mem::I915DeviceFacts* facts) {
  if (!facts) [[unlikely]] return;
  namespace u = intel_mem::uapi_i915;
  facts->fence_count = vgpu_fence_count(info, identity);
  facts->scheduler_caps &= ~(u::kI915SchedulerCapPreemption | u::kI915SchedulerCapSemaphores);
}

// ---------------------------------------------------------------- wells

IntelSklVgpuWells::IntelSklVgpuWells(driver::IRegisterSpace& bar0, ArrayView<const Well> wells) : bar0_(bar0) {
  for (const Well& w : wells) {
    if (count_ == kMaxWells) break;
    wells_[count_++] = w;
  }
}

uint64_t IntelSklVgpuWells::read(uint64_t offset, uint8_t bytes) {
  for (uint32_t i = 0; i < count_; ++i) {
    if (offset != wells_[i].ack && offset != wells_[i].request) continue;
    // A masked register reads its value bits with a zero mask half; the acknowledge mirrors the request.
    return __atomic_load_n(&state_[i], __ATOMIC_ACQUIRE) & 0xFFFFu;
  }
  return bar0_.read(offset, bytes);
}

void IntelSklVgpuWells::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  for (uint32_t i = 0; i < count_; ++i) {
    if (offset != wells_[i].request) continue;
    const uint32_t v = static_cast<uint32_t>(value);
    const uint32_t enable = v >> 16;
    uint32_t old = __atomic_load_n(&state_[i], __ATOMIC_RELAXED);
    uint32_t next;
    do {
      next = (old & ~enable) | (v & enable);
    } while (!__atomic_compare_exchange_n(&state_[i], &old, next, true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
    __atomic_fetch_add(&absorbed_, 1, __ATOMIC_RELAXED);
    return;
  }
  bar0_.write(offset, bytes, value);
}

// ---------------------------------------------------------------- GTT window

uint64_t IntelSklVgpuGtt::read(uint64_t offset, uint8_t bytes) {
  if (!owned(offset)) return 0;
  return gtt_.read(offset, bytes);
}

void IntelSklVgpuGtt::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!owned(offset)) {
    __atomic_fetch_add(&dropped_, 1, __ATOMIC_RELAXED);
    return;
  }
  gtt_.write(offset, bytes, value);
}

// ---------------------------------------------------------------- notifications

void IntelSklVgpuChannel::send_locked(VgpuNotify code) {
  bar0_.write32(pvinfo::kPage + pvinfo::kNotify, static_cast<uint32_t>(code));
  __atomic_fetch_add(&sent_, 1u, __ATOMIC_RELAXED);
}

MemStatus IntelSklVgpuChannel::notify_ppgtt4(bool create, uint64_t pml4) {
  if (!page_aligned(pml4) || pml4 >= kDmaLimit) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  bar0_.write32(pvinfo::kPage + pvinfo::kPdp, static_cast<uint32_t>(pml4));
  bar0_.write32(pvinfo::kPage + pvinfo::kPdp + 4, static_cast<uint32_t>(pml4 >> 32));
  send_locked(create ? VgpuNotify::Ppgtt4Create : VgpuNotify::Ppgtt4Destroy);
  return MemStatus::Ok;
}

MemStatus IntelSklVgpuChannel::notify_ppgtt3(bool create, const uint64_t (&pdps)[pvinfo::kPdpCount]) {
  for (uint64_t pdp : pdps) {
    if (!page_aligned(pdp) || pdp >= kDmaLimit) [[unlikely]] return MemStatus::BadArgument;
  }
  kernel::ScopedMutex lock(mutex_);
  uint32_t offset = pvinfo::kPage + pvinfo::kPdp;
  for (uint64_t pdp : pdps) {
    bar0_.write32(offset, static_cast<uint32_t>(pdp));
    bar0_.write32(offset + 4, static_cast<uint32_t>(pdp >> 32));
    offset += 8;
  }
  send_locked(create ? VgpuNotify::Ppgtt3Create : VgpuNotify::Ppgtt3Destroy);
  return MemStatus::Ok;
}

MemStatus IntelSklVgpuChannel::notify_execlist_context(bool create, uint64_t descriptor) {
  if ((descriptor & kDescriptorValid) == 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  bar0_.write32(pvinfo::kPage + pvinfo::kExeclistDescriptorLow, static_cast<uint32_t>(descriptor));
  bar0_.write32(pvinfo::kPage + pvinfo::kExeclistDescriptorHigh, static_cast<uint32_t>(descriptor >> 32));
  send_locked(create ? VgpuNotify::ExeclistContextCreate : VgpuNotify::ExeclistContextDestroy);
  return MemStatus::Ok;
}

void IntelSklVgpuChannel::set_display_ready(bool ready) {
  kernel::ScopedMutex lock(mutex_);
  bar0_.write32(pvinfo::kPage + pvinfo::kDisplayReady, ready ? 1u : 0u);
}

}  // namespace hardware::intel_skl
