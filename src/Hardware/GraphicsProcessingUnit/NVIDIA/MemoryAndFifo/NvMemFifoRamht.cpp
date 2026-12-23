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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRamht.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {
using G = NvMemFifoGeneration;
constexpr uint32_t kNv04SearchEntries = 16;   // 0x002210 [25:24] = 3: 128 bytes
}  // namespace

bool NvMemFifoRamht::initialize(const NvMemFifoChip& chip, ByteView table) {
  table_ = ByteView();
  bits_ = search_ = count_ = 0;
  for (uint64_t& word : used_) word = 0;
  const G g = chip.generation;
  if (!chip.known() || g > G::G84) [[unlikely]] return false;
  const uint64_t bytes = table.size();
  if (bytes != 0x1000 && bytes != 0x2000 && bytes != 0x4000 && bytes != 0x8000) [[unlikely]] return false;
  generation_ = g;
  nv50_ = g == G::Nv50 || g == G::G84;
  channels_ = chip.channels;
  bits_ = static_cast<uint32_t>(__builtin_ctzll(bytes / 8));
  search_ = nv50_ ? entries() : kNv04SearchEntries;
  table.fill(0);
  table_ = table;
  return true;
}

uint32_t NvMemFifoRamht::hash(uint32_t channel, uint32_t handle) const {
  const uint32_t mask = entries() - 1;
  uint32_t h = 0;
  while (handle != 0) {
    h ^= handle & mask;
    handle >>= bits_;
  }
  h ^= hash_channel(channel) << (bits_ - 4);
  return h & mask;
}

Optional<uint32_t> NvMemFifoRamht::context(uint32_t channel, uint32_t engine, uint32_t instance) const {
  if (bits_ == 0 || (instance & 0xf) != 0) [[unlikely]] return {};
  const uint32_t frame = instance >> 4;
  if (nv50_) {
    // engine << 20 | instance offset >> 4, relative to the channel's instance block.
    if (frame > 0xfffff || engine > 0xfff) [[unlikely]] return {};
    return (engine << 20) | frame;
  }
  if (channel >= channels_) [[unlikely]] return {};
  if (generation_ == G::Nv40) {
    if (frame > 0xfffff || engine > 7) [[unlikely]] return {};
    return (channel << 23) | (engine << 20) | frame;
  }
  if (frame > 0xffff || engine > 0xff) [[unlikely]] return {};
  return 0x80000000u | (channel << 24) | (engine << 16) | frame;
}

Optional<uint32_t> NvMemFifoRamht::find(uint32_t channel, uint32_t handle) const {
  const uint32_t first = hash(channel, handle);
  for (uint32_t i = 0; i < search_; ++i) {
    const uint32_t slot = (first + i) & (entries() - 1);
    if (!used(slot)) continue;
    uint32_t stored = 0, ctx = 0;
    if (!nvmf_load32(table_, uint64_t{slot} * 8, &stored) || !nvmf_load32(table_, uint64_t{slot} * 8 + 4, &ctx)) [[unlikely]] return {};
    if (stored != handle) continue;
    // Before NV50 one table serves every channel: the channel in the context word must match too.
    const uint32_t owner = nv50_ ? 0 : (generation_ == G::Nv40 ? ctx >> 23 : (ctx >> 24) & 0x7f);
    if (owner == hash_channel(channel)) return slot;
  }
  return {};
}

NvMemFifoRamhtStatus NvMemFifoRamht::insert(uint32_t channel, uint32_t handle, uint32_t engine, Optional<uint32_t> instance) {
  if (bits_ == 0) [[unlikely]] return NvMemFifoRamhtStatus::NotInitialized;
  const Optional<uint32_t> ctx = context(channel, engine, instance.has_value() ? instance.value() : kNvmfRamhtSoftwareInstance);
  if (!ctx.has_value()) [[unlikely]] return NvMemFifoRamhtStatus::BadArgument;
  if (find(channel, handle).has_value()) [[unlikely]] return NvMemFifoRamhtStatus::Exists;
  const uint32_t first = hash(channel, handle);
  for (uint32_t i = 0; i < search_; ++i) {
    const uint32_t slot = (first + i) & (entries() - 1);
    if (used(slot)) continue;
    if (!nvmf_store32(table_, uint64_t{slot} * 8, handle) || !nvmf_store32(table_, uint64_t{slot} * 8 + 4, ctx.value())) [[unlikely]] {
      return NvMemFifoRamhtStatus::BadArgument;
    }
    used_[slot >> 6] |= uint64_t{1} << (slot & 63);
    ++count_;
    return NvMemFifoRamhtStatus::Ok;
  }
  return NvMemFifoRamhtStatus::Full;
}

Optional<uint32_t> NvMemFifoRamht::lookup(uint32_t channel, uint32_t handle) const {
  if (bits_ == 0) [[unlikely]] return {};
  const Optional<uint32_t> slot = find(channel, handle);
  if (!slot.has_value()) return {};
  uint32_t ctx = 0;
  if (!nvmf_load32(table_, uint64_t{slot.value()} * 8 + 4, &ctx)) [[unlikely]] return {};
  return ctx;
}

bool NvMemFifoRamht::remove(uint32_t channel, uint32_t handle) {
  if (bits_ == 0) [[unlikely]] return false;
  const Optional<uint32_t> slot = find(channel, handle);
  if (!slot.has_value()) [[unlikely]] return false;
  const uint32_t s = slot.value();
  if (!nvmf_store32(table_, uint64_t{s} * 8, 0) || !nvmf_store32(table_, uint64_t{s} * 8 + 4, 0)) [[unlikely]] return false;
  used_[s >> 6] &= ~(uint64_t{1} << (s & 63));
  --count_;
  return true;
}

Optional<uint32_t> NvMemFifoRamht::nv04_config(uint32_t offset) const {
  // [8:4] holds the PRAMIN offset >> 12: a 4 KiB aligned table in the first 128 KiB.
  if (bits_ == 0 || nv50_ || (offset & 0xfff) != 0 || offset >= 0x20000) [[unlikely]] return {};
  return (3u << 24) | ((bits_ - 9) << 16) | (offset >> 8);
}

}  // namespace hardware::nv_memfifo
