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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapiVm.hpp"

namespace hardware::nv_memfifo {

namespace {

using E = NvMemFifoErrno;
using R = NvMemFifoMapResult;

constexpr uint8_t kShifts[] = {21, 17, 16, 12};

bool is_system(NvMemFifoAperture a) { return a == NvMemFifoAperture::SystemCoherent || a == NvMemFifoAperture::SystemNonCoherent; }

E map_errno(R result) {
  switch (result) {
    case R::Done: return E::Ok;
    case R::OutOfMemory: return E::Enomem;
    default: return E::Einval;
  }
}

// How many bytes of a buffer one compression tag line covers in the chip's format (9.5.1-9.5.3, nvmf_comptagline); 0 where the host
// writes no tags (VER3: GSP-RM's).
uint64_t tag_span(const NvMemFifoChip& chip, uint32_t big_page_bytes) {
  switch (chip.mmu) {
    case NvMemFifoMmuFormat::Nv50: return 0x10000;
    case NvMemFifoMmuFormat::Gf100: return chip.chipset >= 0x120 ? 0x20000 : big_page_bytes;
    case NvMemFifoMmuFormat::Ver2: return 0x10000;
    default: return 0;
  }
}

}  // namespace

NvMemFifoUapiVm::NvMemFifoUapiVm(const NvMemFifoChip& chip, allocators::IAllocator& allocator, NvMemFifoAddressSpace& space,
                                 const NvMemFifoUapiClient& client, INvMemFifoUapiVmBuffers& buffers, uint64_t cpu_page_bytes)
    : chip_(chip), space_(space), client_(client), buffers_(buffers), cpu_page_(cpu_page_bytes), mappings_(allocator), sparse_(allocator) {}

NvMemFifoUapiVm::~NvMemFifoUapiVm() { clear(); }

uint8_t NvMemFifoUapiVm::choose_page_shift(const NvMemFifoUapiVmBuffer& buffer, uint64_t va, uint64_t bytes, uint64_t bo_offset) const {
  for (const uint8_t s : kShifts) {
    if (s > buffer.page_shift) continue;
    const NvMemFifoUapiPageCaps caps = nvmf_uapi_page_caps(chip_, space_.big_page_bytes(), s);
    if (!caps.exists || !(is_system(buffer.aperture) ? caps.host : caps.vram)) continue;
    const uint64_t mask = (uint64_t{1} << s) - 1;
    if (((va | bytes | bo_offset) & mask) != 0) continue;
    if (buffer.chunks.empty() ? ((buffer.physical + bo_offset) & mask) != 0 : s > buffer.chunk_shift) continue;
    return s;
  }
  return 0;
}

NvMemFifoErrno NvMemFifoUapiVm::check(const NvMemFifoUapiVmBindOp& op) {
  if (!client_.vm_bind_enabled()) [[unlikely]] return E::Enosys;
  if (op.op > kNvmfVmBindOpUnmap || (op.flags & ~kNvmfVmBindSparse) != 0 || op.pad != 0) [[unlikely]] return E::Einval;
  const uint64_t mask = cpu_page_ - 1;
  if (((op.addr | op.range) & mask) != 0 || !client_.user_range(op.addr, op.range)) [[unlikely]] return E::Einval;
  if (op.addr < space_.start() || op.addr + op.range > space_.end()) [[unlikely]] return E::Einval;
  const bool sparse = (op.flags & kNvmfVmBindSparse) != 0;
  if (op.op != kNvmfVmBindOpMap) return E::Ok;
  if (sparse) return op.handle == 0 ? E::Ok : E::Einval;
  if ((op.bo_offset & mask) != 0) [[unlikely]] return E::Einval;
  const Optional<NvMemFifoUapiVmBuffer> buffer = buffers_.lookup(op.handle);
  if (!buffer.has_value()) [[unlikely]] return E::Enoent;
  const uint64_t size = buffer.value().size;
  if (op.bo_offset >= size || op.range > size - op.bo_offset) [[unlikely]] return E::Einval;
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiVm::run(ArrayView<const NvMemFifoUapiVmBindOp> ops) {
  for (const NvMemFifoUapiVmBindOp& op : ops) {
    const E e = check(op);
    if (e != E::Ok) [[unlikely]] return e;
  }
  for (const NvMemFifoUapiVmBindOp& op : ops) {
    const E e = run_one(op);
    if (e != E::Ok) [[unlikely]] return e;
  }
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiVm::run_one(const NvMemFifoUapiVmBindOp& op) {
  const bool sparse = (op.flags & kNvmfVmBindSparse) != 0;
  if (op.op == kNvmfVmBindOpMap && sparse) {
    if (!sparse_.reserve(sparse_.count() + 1)) [[unlikely]] return E::Enomem;
    const R r = space_.set_sparse(op.addr, op.range);
    if (r != R::Done) [[unlikely]] return map_errno(r);
    (void)sparse_.push_back(Region{op.addr, op.range});   // capacity reserved above
    changed_ = true;
    return E::Ok;
  }
  if (op.op == kNvmfVmBindOpMap) {
    const Optional<NvMemFifoUapiVmBuffer> buffer = buffers_.lookup(op.handle);
    if (!buffer.has_value()) [[unlikely]] return E::Enoent;
    return replace(op.addr, op.range, &buffer.value(), op.bo_offset);
  }
  if (!sparse) return replace(op.addr, op.range, nullptr, 0);
  for (uint64_t i = 0; i < sparse_.count(); ++i) {
    if (sparse_[i].va != op.addr || sparse_[i].bytes != op.range) continue;
    const E e = replace(op.addr, op.range, nullptr, 0);
    if (e != E::Ok) [[unlikely]] return e;
    const R r = space_.clear_sparse(op.addr, op.range);
    if (r != R::Done) [[unlikely]] return map_errno(r);
    (void)sparse_.remove_at(i);
    changed_ = true;
    return E::Ok;
  }
  return E::Einval;   // no region of exactly this range
}

uint64_t NvMemFifoUapiVm::first_ending_after(uint64_t va) const {
  uint64_t lo = 0;
  uint64_t hi = mappings_.count();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    const Mapping& m = mappings_[mid];
    if (m.va + m.bytes > va) hi = mid;
    else lo = mid + 1;
  }
  return lo;
}

bool NvMemFifoUapiVm::insert(const Mapping& mapping) {
  const uint64_t at = first_ending_after(mapping.va);
  return mappings_.insert(at, mapping);
}

NvMemFifoErrno NvMemFifoUapiVm::prepare(const Piece& piece) {
  // NV50 chooses the page size per PDE: tables of the new size cannot be made while the old pages are still in the same PDE, so the old
  // mappings go first there. A 2 MiB page needs no table below PD0.
  if (chip_.mmu == NvMemFifoMmuFormat::Nv50 || piece.page_shift == 21) return E::Ok;
  return map_errno(space_.preallocate(piece.va, piece.bytes, piece.page_shift));
}

NvMemFifoErrno NvMemFifoUapiVm::map_piece(const NvMemFifoUapiVmBuffer& buffer, const Piece& piece) {
  NvMemFifoMapRequest request;
  request.aperture = buffer.aperture;
  request.kind = buffer.kind;
  request.page_shift = piece.page_shift;
  // Compression tags follow the buffer: a mapping starting on a tag-line boundary of the buffer starts at the matching line. Elsewhere,
  // and below 64 KiB pages, the kind falls back to its uncompressed kind (nvmf_choose_kind).
  const uint64_t span = tag_span(chip_, space_.big_page_bytes());
  const uint64_t s = uint64_t{1} << piece.page_shift;
  const uint64_t chunk = uint64_t{1} << buffer.chunk_shift;
  bool tags = buffer.tags && span != 0 && piece.page_shift >= 16 && piece.bo_offset % span == 0;
  if (tags && !buffer.chunks.empty() && piece.page_shift < buffer.chunk_shift && chunk % span != 0) tags = false;
  const uint64_t lines_per_span = chip_.mmu == NvMemFifoMmuFormat::Nv50 ? buffer.nv50_comp : 1;
  auto first_line = [&](uint64_t offset) { return buffer.comptag_first + static_cast<uint32_t>((offset / span) * lines_per_span); };
  request.tags = tags;
  request.nv50_comp = tags ? buffer.nv50_comp : 0;

  if (buffer.chunks.empty() || piece.page_shift == buffer.chunk_shift) {
    request.va = piece.va;
    request.bytes = piece.bytes;
    if (buffer.chunks.empty()) {
      request.physical = buffer.physical + piece.bo_offset;
    } else if (!buffer.chunks.try_subview(piece.bo_offset >> piece.page_shift, piece.bytes >> piece.page_shift, &request.pages)) [[unlikely]] {
      return E::Einval;
    }
    if (tags) request.comptag_first = first_line(piece.bo_offset);
    return map_errno(space_.map(request));
  }

  // Pages smaller than the chunks: one contiguous request per chunk the range touches.
  const uint64_t end = piece.bo_offset + piece.bytes;
  for (uint64_t at = piece.bo_offset; at < end;) {
    const uint64_t within = at & (chunk - 1);
    const uint64_t n = chunk - within < end - at ? chunk - within : end - at;
    uint64_t base = 0;
    if (!buffer.chunks.try_get(at >> buffer.chunk_shift, &base) || (n & (s - 1)) != 0) [[unlikely]] {
      if (at != piece.bo_offset) (void)space_.unmap(piece.va, at - piece.bo_offset);
      return E::Einval;
    }
    request.va = piece.va + (at - piece.bo_offset);
    request.bytes = n;
    request.physical = base + within;
    if (tags) request.comptag_first = first_line(at);
    const R r = space_.map(request);
    if (r != R::Done) [[unlikely]] {
      if (at != piece.bo_offset) (void)space_.unmap(piece.va, at - piece.bo_offset);
      return map_errno(r);
    }
    at += n;
  }
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiVm::replace(uint64_t va, uint64_t bytes, const NvMemFifoUapiVmBuffer* buffer, uint64_t bo_offset) {
  const uint64_t end = va + bytes;
  const uint64_t i0 = first_ending_after(va);
  uint64_t i1 = i0;
  while (i1 < mappings_.count() && mappings_[i1].va < end) ++i1;

  // The parts of the first and last covered mapping that stay, with their own page size.
  Piece kept[2];
  uint64_t kept_object[2] = {0, 0};
  Optional<NvMemFifoUapiVmBuffer> kept_buffer[2];
  uint32_t kept_count = 0;
  if (i0 < i1) {
    const Mapping first = mappings_[i0];
    const Mapping last = mappings_[i1 - 1];
    if (first.va < va) {
      kept[kept_count] = Piece{first.va, va - first.va, first.bo_offset, 0};
      kept_object[kept_count++] = first.object;
    }
    if (last.va + last.bytes > end) {
      kept[kept_count] = Piece{end, last.va + last.bytes - end, last.bo_offset + (end - last.va), 0};
      kept_object[kept_count++] = last.object;
    }
  }
  for (uint32_t k = 0; k < kept_count; ++k) {
    kept_buffer[k] = buffers_.object(kept_object[k]);
    if (!kept_buffer[k].has_value()) [[unlikely]] return E::Einval;
    kept[k].page_shift = choose_page_shift(kept_buffer[k].value(), kept[k].va, kept[k].bytes, kept[k].bo_offset);
    if (kept[k].page_shift == 0) [[unlikely]] return E::Einval;
  }
  Piece fresh;
  if (buffer != nullptr) {
    fresh = Piece{va, bytes, bo_offset, choose_page_shift(*buffer, va, bytes, bo_offset)};
    if (fresh.page_shift == 0) [[unlikely]] return E::Einval;
  }
  if (i0 == i1 && buffer == nullptr) return E::Ok;   // nothing mapped there

  // Everything that can fail for lack of memory, before anything is taken out.
  for (uint32_t k = 0; k < kept_count; ++k) {
    const E e = prepare(kept[k]);
    if (e != E::Ok) [[unlikely]] return e;
  }
  if (buffer != nullptr) {
    const E e = prepare(fresh);
    if (e != E::Ok) [[unlikely]] return e;
  }
  if (!mappings_.reserve(mappings_.count() + kept_count + 1)) [[unlikely]] return E::Enomem;

  // The kept parts take their references before the covered mappings drop theirs, so no object is freed on the way.
  for (uint32_t k = 0; k < kept_count; ++k) buffers_.reference(kept_object[k]);
  E result = E::Ok;
  for (uint64_t i = i1; i > i0; --i) {
    const Mapping m = mappings_[i - 1];
    const R r = space_.unmap(m.va, m.bytes);
    if (r != R::Done && result == E::Ok) [[unlikely]] result = map_errno(r);
    (void)mappings_.remove_at(i - 1);
    buffers_.release(m.object);
    changed_ = true;
  }
  for (uint32_t k = 0; k < kept_count; ++k) {
    const E e = map_piece(kept_buffer[k].value(), kept[k]);
    if (e != E::Ok || !insert(Mapping{kept[k].va, kept[k].bytes, kept[k].bo_offset, kept_object[k], kept[k].page_shift})) [[unlikely]] {
      buffers_.release(kept_object[k]);
      if (result == E::Ok) result = e != E::Ok ? e : E::Enomem;
    }
  }
  if (result != E::Ok) [[unlikely]] return result;
  if (buffer == nullptr) return E::Ok;
  const E e = map_piece(*buffer, fresh);
  if (e != E::Ok) [[unlikely]] return e;
  buffers_.reference(buffer->object);
  if (!insert(Mapping{va, bytes, bo_offset, buffer->object, fresh.page_shift})) [[unlikely]] {
    (void)space_.unmap(va, bytes);
    buffers_.release(buffer->object);
    return E::Enomem;
  }
  changed_ = true;
  return E::Ok;
}

void NvMemFifoUapiVm::clear() {
  for (uint64_t i = mappings_.count(); i > 0; --i) {
    const Mapping m = mappings_[i - 1];
    (void)space_.unmap(m.va, m.bytes);
    (void)mappings_.remove_at(i - 1);
    buffers_.release(m.object);
    changed_ = true;
  }
  for (uint64_t i = sparse_.count(); i > 0; --i) {
    (void)space_.clear_sparse(sparse_[i - 1].va, sparse_[i - 1].bytes);
    (void)sparse_.remove_at(i - 1);
    changed_ = true;
  }
}

}  // namespace hardware::nv_memfifo
