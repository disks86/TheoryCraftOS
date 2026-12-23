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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Objects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_nv30 {

namespace mf = nv_memfifo;

Nv30Status Nv30Objects::initialize(const Nv30Chip& chip, Nv30Instmem& instmem) {
  instmem_ = nullptr;
  if (!instmem.ready()) [[unlikely]] return Nv30Status::Unsupported;
  const mf::NvMemFifoPraminLayout& layout = instmem.layout();
  table_ = instmem.shadow(layout.ramht_offset, layout.ramht_bytes);
  if (table_.empty() || !ramht_.initialize(instmem.fifo_chip(), table_)) [[unlikely]] return Nv30Status::BadArgument;
  instmem_ = &instmem;
  chip_ = chip;
  return Nv30Status::Ok;
}

Optional<uint32_t> Nv30Objects::ramht_config() const {
  if (!instmem_) [[unlikely]] return {};
  return ramht_.nv04_config(instmem_->layout().ramht_offset);
}

Optional<uint32_t> Nv30Objects::place(uint32_t bytes, ArrayView<const uint32_t> words) {
  if (!instmem_ || words.size() * 4 > bytes) [[unlikely]] return {};
  const Optional<uint32_t> at = instmem_->allocate(Nv30InstRegion::Objects, bytes, 16);
  if (!at.has_value()) return {};
  const uint32_t instance = at.value();
  const uint32_t rounded = (bytes + 15u) & ~15u;
  const ByteView view = instmem_->shadow(instance, rounded);
  bool ok = !view.empty();
  if (ok) view.fill(0);
  for (uint64_t i = 0; ok && i < words.size(); ++i) ok = mf::nvmf_store32(view, 4 * i, words[i]);
  if (!ok || !instmem_->commit(instance, rounded)) [[unlikely]] {
    (void)instmem_->release(instance);
    return {};
  }
  return instance;
}

Optional<uint32_t> Nv30Objects::create_dma(uint32_t cls, mf::NvMemFifoDmaTarget target, mf::NvMemFifoDmaAccess access, uint64_t start,
                                           uint64_t limit) {
  if (cls != mf::kNvmfDmaFromMemory && cls != mf::kNvmfDmaToMemory && cls != mf::kNvmfDmaInMemory) [[unlikely]] return {};
  uint8_t bytes[16] = {};
  if (!mf::nvmf_nv04_dma_object(ByteView(bytes), cls, target, access, start, limit)) [[unlikely]] return {};
  uint32_t words[4] = {};
  for (uint32_t i = 0; i < 4; ++i) (void)mf::nvmf_load32(ConstByteView(bytes), 4 * i, &words[i]);
  return place(16, ArrayView<const uint32_t>(words));
}

Optional<uint32_t> Nv30Objects::create_gart_dma(uint32_t cls, uint32_t gart_instance, uint32_t gart_bytes, uint64_t start, uint64_t limit) {
  if (!instmem_ || (cls != mf::kNvmfDmaFromMemory && cls != mf::kNvmfDmaToMemory && cls != mf::kNvmfDmaInMemory)) [[unlikely]] return {};
  const ByteView gart = instmem_->shadow(gart_instance, gart_bytes);
  uint8_t bytes[16] = {};
  if (gart.empty() || !mf::nvmf_nv04_gart_dma_object(ByteView(bytes), gart, cls, start, limit)) [[unlikely]] return {};
  uint32_t words[4] = {};
  for (uint32_t i = 0; i < 4; ++i) (void)mf::nvmf_load32(ConstByteView(bytes), 4 * i, &words[i]);
  return place(16, ArrayView<const uint32_t>(words));
}

Optional<uint32_t> Nv30Objects::create_graphics(uint32_t cls, bool big_endian) {
  if (cls == 0 || cls > 0xffff) [[unlikely]] return {};
  if (chip_.rankine) {
    const uint32_t words[4] = {cls | (big_endian ? (1u << 19) : 0u), 0, 0, 0};
    return place(kNv30RankineObjectBytes, ArrayView<const uint32_t>(words));
  }
  const uint32_t words[5] = {cls, 0, big_endian ? (1u << 24) : 0u, 0, 0};
  return place(kNv30CurieObjectBytes, ArrayView<const uint32_t>(words));
}

Optional<uint32_t> Nv30Objects::create_mpeg() {
  if (!chip_.has_mpeg) [[unlikely]] return {};
  const uint32_t words[4] = {kNv30MpegClass, 0, 0, 0};
  return place(16, ArrayView<const uint32_t>(words));
}

bool Nv30Objects::destroy(uint32_t instance, uint32_t bytes) {
  if (!instmem_ || bytes == 0) [[unlikely]] return false;
  const uint32_t rounded = (bytes + 15u) & ~15u;
  const ByteView view = instmem_->shadow(instance, rounded);
  if (view.empty()) [[unlikely]] return false;
  view.fill(0);
  if (!instmem_->commit(instance, rounded)) [[unlikely]] return false;
  return instmem_->release(instance);
}

// Writes the search window that starts at `first_slot` (the slots an insertion or a removal can have changed) to the hardware. A new entry
// is written context first, so that a lookup that sees its handle also sees its context; a removed entry handle first, so that no lookup
// finds the handle with a cleared context.
bool Nv30Objects::commit_window(uint32_t first_slot, bool context_first) {
  const uint32_t mask = ramht_.entries() - 1;
  const uint32_t base = instmem_->layout().ramht_offset;
  for (uint32_t i = 0; i < ramht_.search_entries(); ++i) {
    const uint32_t slot = (first_slot + i) & mask;
    uint32_t handle = 0, context = 0;
    if (!mf::nvmf_load32(table_, uint64_t{slot} * 8, &handle) || !mf::nvmf_load32(table_, uint64_t{slot} * 8 + 4, &context)) [[unlikely]]
      return false;
    const uint32_t at = base + slot * 8;
    const bool ok = context_first ? (instmem_->write32(at + 4, context) && instmem_->write32(at, handle))
                                  : (instmem_->write32(at, handle) && instmem_->write32(at + 4, context));
    if (!ok) [[unlikely]] return false;
  }
  uint32_t last = 0;
  return instmem_->read32(base + ((first_slot + ramht_.search_entries() - 1) & mask) * 8 + 4, &last);
}

mf::NvMemFifoRamhtStatus Nv30Objects::bind(uint32_t channel, uint32_t handle, Nv30Engine engine, Optional<uint32_t> instance) {
  if (!instmem_) [[unlikely]] return mf::NvMemFifoRamhtStatus::NotInitialized;
  const mf::NvMemFifoRamhtStatus status = ramht_.insert(channel, handle, static_cast<uint32_t>(engine), instance);
  if (status != mf::NvMemFifoRamhtStatus::Ok) return status;
  if (!commit_window(ramht_.hash(channel, handle), true)) [[unlikely]] {
    (void)ramht_.remove(channel, handle);
    (void)commit_window(ramht_.hash(channel, handle), false);
    return mf::NvMemFifoRamhtStatus::BadArgument;
  }
  return status;
}

bool Nv30Objects::unbind(uint32_t channel, uint32_t handle) {
  if (!instmem_ || !ramht_.remove(channel, handle)) [[unlikely]] return false;
  return commit_window(ramht_.hash(channel, handle), false);
}

uint32_t Nv30Objects::unbind_channel(uint32_t channel) {
  if (!instmem_) [[unlikely]] return 0;
  uint32_t removed = 0;
  for (uint32_t slot = 0; slot < ramht_.entries(); ++slot) {
    uint32_t handle = 0, context = 0;
    if (!mf::nvmf_load32(table_, uint64_t{slot} * 8, &handle) || !mf::nvmf_load32(table_, uint64_t{slot} * 8 + 4, &context)) [[unlikely]]
      break;
    if (context == 0) continue;
    const uint32_t owner = chip_.rankine ? (context >> 24) & 0x1f : (context >> 23) & 0x1f;
    if (owner != channel) continue;
    if (unbind(channel, handle)) ++removed;
  }
  return removed;
}

}  // namespace hardware::nv_nv30
