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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapiPushbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using E = NvMemFifoErrno;
using M = NvMemFifoPushbufMode;

constexpr uint32_t kPlaceable = kNvmfDomainVram | kNvmfDomainGart;
constexpr uint64_t kGpLengthMask = kNvmfMaxSegmentBytes;   // [22:0]; bit 23 is NO_PREFETCH
constexpr uint32_t kJumpReach = 0x20000000u;               // the NV04 JUMP holds a 29-bit offset

// The domains a buffer may take for this submission: what the request allows, of what the buffer was created for (CPU memory is system
// memory, which GART maps).
uint32_t placeable(uint32_t valid_domains, uint32_t buffer_domains) {
  uint32_t created = buffer_domains & kPlaceable;
  if ((buffer_domains & kNvmfDomainCpu) != 0) created |= kNvmfDomainGart;
  return valid_domains & kPlaceable & created;
}

// The byte length of a push: GPFIFO lengths carry NO_PREFETCH in bit 23 and have no bits above it.
bool push_length(M mode, uint64_t length, uint64_t* bytes) {
  if (mode == M::Gpfifo) {
    if ((length & ~(kGpLengthMask | kNvmfPushNoPrefetch)) != 0) [[unlikely]] return false;
    *bytes = length & kGpLengthMask;
    return true;
  }
  *bytes = length;
  return true;
}

E wait_errno(NvMemFifoWait wait) {
  switch (wait) {
    case NvMemFifoWait::Ok: return E::Ok;
    case NvMemFifoWait::Timeout: return E::Ebusy;
    case NvMemFifoWait::NoDevice: return E::Enodev;
    case NvMemFifoWait::Unsupported: return E::Enosys;
    case NvMemFifoWait::BadArgument: return E::Einval;
  }
  return E::Einval;
}

}  // namespace

NvMemFifoPushbufMode nvmf_uapi_pushbuf_mode(const NvMemFifoChip& chip) {
  if (chip.gpfifo) return M::Gpfifo;
  return chip.chipset >= 0x25 ? M::Call : M::Jump;
}

uint32_t nvmf_uapi_reloc_value(const NvMemFifoUapiPushbufReloc& reloc, const NvMemFifoUapiPlacement& target) {
  const uint64_t address = target.offset + reloc.data;
  uint32_t value = reloc.data;
  if ((reloc.flags & kNvmfRelocLow) != 0) value = static_cast<uint32_t>(address);
  else if ((reloc.flags & kNvmfRelocHigh) != 0) value = static_cast<uint32_t>(address >> 32);
  if ((reloc.flags & kNvmfRelocOr) != 0) value |= target.domain == kNvmfDomainGart ? reloc.tor : reloc.vor;
  return value;
}

NvMemFifoErrno NvMemFifoUapiPushbuf::check(const NvMemFifoUapiClient& client, const NvMemFifoUapiGemPushbuf& request,
                                           ArrayView<const NvMemFifoUapiPushbufBo> bos, ArrayView<const NvMemFifoUapiPushbufReloc> relocs,
                                           ArrayView<const NvMemFifoUapiPushbufPush> pushes) {
  checked_ = false;
  placed_ = false;
  relocated_ = 0;
  updated_ = 0;
  // A client on VM_BIND manages its own VA space: the kernel cannot place buffers in it for the legacy interface.
  if (client.vm_bind_enabled()) [[unlikely]] return E::Enosys;
  if (request.nr_buffers > kNvmfPushbufMaxBuffers || request.nr_relocs > kNvmfPushbufMaxRelocs || request.nr_push > kNvmfPushbufMaxPush)
      [[unlikely]] {
    return E::Einval;
  }
  if (bos.size() != request.nr_buffers || relocs.size() != request.nr_relocs || pushes.size() != request.nr_push ||
      placements_.size() < bos.size()) [[unlikely]] {
    return E::Einval;
  }

  // Each buffer once, known, with a domain it may be placed in. The placements double as scratch here: domains and size per buffer, for
  // the checks below; place_and_relocate() overwrites them. (At most 1024 buffers: the pairwise duplicate test stays cheap.)
  for (uint64_t i = 0; i < bos.size(); ++i) {
    for (uint64_t j = 0; j < i; ++j) {
      if (bos[j].handle == bos[i].handle) [[unlikely]] return E::Einval;
    }
    const Optional<NvMemFifoUapiPushbufBuffer> buffer = buffers_.lookup(bos[i].handle);
    if (!buffer.has_value()) [[unlikely]] return E::Enoent;
    const uint32_t domains = placeable(bos[i].valid_domains, buffer.value().domains);
    if (domains == 0) [[unlikely]] return E::Einval;
    placements_[i] = NvMemFifoUapiPlacement{domains, buffer.value().size};
  }

  for (const NvMemFifoUapiPushbufReloc& r : relocs) {
    if (r.reloc_bo_index >= bos.size() || r.bo_index >= bos.size()) [[unlikely]] return E::Einval;
    if ((r.flags & ~(kNvmfRelocLow | kNvmfRelocHigh | kNvmfRelocOr)) != 0) [[unlikely]] return E::Einval;
    if ((r.flags & (kNvmfRelocLow | kNvmfRelocHigh)) == (kNvmfRelocLow | kNvmfRelocHigh)) [[unlikely]] return E::Einval;
    const uint64_t size = placements_[r.reloc_bo_index].offset;
    if ((r.reloc_bo_offset & 3) != 0 || r.reloc_bo_offset > size || size - r.reloc_bo_offset < 4) [[unlikely]] return E::Einval;
  }

  const M mode = nvmf_uapi_pushbuf_mode(chip_);
  const uint64_t minimum = mode == M::Jump ? 8 : 4;
  for (const NvMemFifoUapiPushbufPush& p : pushes) {
    if (p.bo_index >= bos.size()) [[unlikely]] return E::Einval;
    uint64_t bytes = 0;
    if (!push_length(mode, p.length, &bytes)) [[unlikely]] return E::Einval;
    const uint64_t size = placements_[p.bo_index].offset;
    if (bytes < minimum || ((p.offset | bytes) & 3) != 0 || p.offset > size || bytes > size - p.offset) [[unlikely]] return E::Einval;
  }

  buffer_count_ = bos.size();
  reloc_count_ = relocs.size();
  push_count_ = pushes.size();
  checked_ = true;
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiPushbuf::place_and_relocate(ArrayView<NvMemFifoUapiPushbufBo> bos, ArrayView<const NvMemFifoUapiPushbufReloc> relocs) {
  if (!checked_ || bos.size() != buffer_count_ || relocs.size() != reloc_count_) [[unlikely]] return E::Einval;
  for (uint64_t i = 0; i < bos.size(); ++i) {
    const uint32_t domains = placements_[i].domain;   // from check()
    NvMemFifoUapiPlacement placed;
    const E e = buffers_.place(bos[i].handle, domains, &placed);
    if (e != E::Ok) [[unlikely]] return e;
    if ((placed.domain != kNvmfDomainVram && placed.domain != kNvmfDomainGart) || (placed.domain & domains) == 0) [[unlikely]] {
      return E::Einval;   // the GEM layer placed it somewhere it was not asked to
    }
    placements_[i] = placed;
    NvMemFifoUapiPresumed& presumed = bos[i].presumed;
    const bool same = presumed.valid != 0 && presumed.domain == placed.domain && presumed.offset == placed.offset;
    if (!same) {
      presumed = NvMemFifoUapiPresumed{0, placed.domain, placed.offset};
      ++updated_;
    }
  }
  placed_ = true;

  for (const NvMemFifoUapiPushbufReloc& r : relocs) {
    if (bos[r.bo_index].presumed.valid != 0) continue;   // userspace's presumed address was right: the word already holds it
    const ByteView view = buffers_.cpu_view(bos[r.reloc_bo_index].handle);
    if (view.empty()) [[unlikely]] return E::Enomem;
    if (!nvmf_store32(view, r.reloc_bo_offset, nvmf_uapi_reloc_value(r, placements_[r.bo_index]))) [[unlikely]] return E::Einval;
    ++relocated_;
  }
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiPushbuf::gp_entries(ArrayView<const NvMemFifoUapiPushbufPush> pushes, ArrayView<NvMemFifoGpEntry> out,
                                                uint64_t* count) {
  *count = 0;
  if (!placed_ || pushes.size() != push_count_ || nvmf_uapi_pushbuf_mode(chip_) != M::Gpfifo) [[unlikely]] return E::Einval;
  NvMemFifoUapiGpBuilder builder(chip_, out);
  for (const NvMemFifoUapiPushbufPush& p : pushes) {
    const uint64_t base = placements_[p.bo_index].offset;
    const uint64_t bytes = p.length & kGpLengthMask;
    if (base > ~uint64_t{0} - p.offset) [[unlikely]] return E::Einval;
    const E e = builder.add(base + p.offset, bytes, (p.length & kNvmfPushNoPrefetch) != 0);
    if (e != E::Ok) [[unlikely]] return e;
  }
  const E e = builder.finish();
  if (e != E::Ok) [[unlikely]] return e;
  *count = builder.count();
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiPushbuf::submit_legacy(NvMemFifoDmaRing& ring, uint32_t ring_address, driver::IRegisterSpace& userd,
                                                   driver::ITimeSource& time, ArrayView<const NvMemFifoUapiPushbufBo> bos,
                                                   ArrayView<const NvMemFifoUapiPushbufPush> pushes) {
  const M mode = nvmf_uapi_pushbuf_mode(chip_);
  if (!placed_ || bos.size() != buffer_count_ || pushes.size() != push_count_ || mode == M::Gpfifo) [[unlikely]] return E::Einval;
  if (pushes.empty()) return E::Ok;
  // Every address first, so that nothing is written for a submission that cannot be made whole.
  const uint64_t reach = mode == M::Jump ? kJumpReach : (uint64_t{1} << 32);
  for (const NvMemFifoUapiPushbufPush& p : pushes) {
    const uint64_t base = placements_[p.bo_index].offset;
    if (base >= reach || p.offset >= reach - base) [[unlikely]] return E::Einval;
  }
  // One reservation for the whole submission: the words are contiguous, so each JUMP's return target is known before anything is
  // written, and a full ring leaves the ring untouched.
  const uint32_t per_push = mode == M::Call ? 1 : 2;
  const uint32_t words = static_cast<uint32_t>(pushes.size()) * per_push;
  const E reserved = wait_errno(ring.reserve(userd, time, words));
  if (reserved != E::Ok) [[unlikely]] return reserved;
  const ArrayView<uint32_t> space = ring.space();
  if (space.size() < words) [[unlikely]] return E::Einval;
  const uint64_t first = ring.current();

  if (mode == M::Jump) {
    // Each push ends with a JUMP back to the ring word after its JUMP and NOP; patched unless it is already there.
    uint64_t index = first;
    for (const NvMemFifoUapiPushbufPush& p : pushes) {
      const uint64_t back = uint64_t{ring_address} + (index + 2) * 4;
      index += 2;
      if (back >= kJumpReach) [[unlikely]] return E::Einval;
      const uint32_t command = nvmf_nv04_jump(static_cast<uint32_t>(back));
      const ByteView view = buffers_.cpu_view(bos[p.bo_index].handle);
      if (view.empty()) [[unlikely]] return E::Enomem;
      const uint64_t slot = p.offset + (p.length - 8);
      uint32_t present = 0;
      if (!nvmf_load32(view, slot, &present)) [[unlikely]] return E::Einval;
      if (present != command && !nvmf_store32(view, slot, command)) [[unlikely]] return E::Einval;
    }
  }
  uint64_t at = 0;
  for (const NvMemFifoUapiPushbufPush& p : pushes) {
    const uint32_t address = static_cast<uint32_t>(placements_[p.bo_index].offset + p.offset);
    if (mode == M::Call) {
      space[at++] = nvmf_nv04_call(address);
    } else {
      space[at++] = nvmf_nv04_jump(address);
      space[at++] = 0;
    }
  }
  if (!ring.advance(words)) [[unlikely]] return E::Einval;
  return E::Ok;
}

void nvmf_uapi_pushbuf_reply(const NvMemFifoChip& chip, uint32_t ring_address, uint32_t ring_current, uint64_t vram_available,
                             uint64_t gart_available, NvMemFifoUapiGemPushbuf* request) {
  switch (nvmf_uapi_pushbuf_mode(chip)) {
    case M::Gpfifo: request->suffix0 = 0; break;
    case M::Call: request->suffix0 = kNvmfPushReturn; break;
    case M::Jump: request->suffix0 = nvmf_nv04_jump(static_cast<uint32_t>(uint64_t{ring_address} + (uint64_t{ring_current} + 2) * 4)); break;
  }
  request->suffix1 = 0;
  request->vram_available = vram_available;
  request->gart_available = gart_available;
}

NvMemFifoErrno nvmf_uapi_submit_gp(NvMemFifoGpfifoRing& ring, driver::IRegisterSpace& userd, driver::ITimeSource& time,
                                   ArrayView<const NvMemFifoGpEntry> entries) {
  if (entries.empty()) return E::Ok;
  if (entries.size() >= ring.entries()) [[unlikely]] return E::Einval;
  const E reserved = wait_errno(ring.reserve(userd, time, static_cast<uint32_t>(entries.size())));
  if (reserved != E::Ok) [[unlikely]] return reserved;
  for (const NvMemFifoGpEntry& entry : entries) {
    if (ring.push(entry) != NvMemFifoGpError::None) [[unlikely]] return E::Einval;
  }
  return E::Ok;
}

}  // namespace hardware::nv_memfifo
