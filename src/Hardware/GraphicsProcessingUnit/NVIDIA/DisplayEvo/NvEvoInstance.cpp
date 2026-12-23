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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"

namespace hardware::nv_evo {
namespace {

enum class CtxDmaForm : uint8_t { None, Nv50, Gf100, Gf119, Gv100 };

CtxDmaForm form_of(const NvEvoChip& chip) {
  if (!chip.has_ctxdma) return CtxDmaForm::None;
  switch (chip.family) {
    case NvEvoFamily::Evo1: return chip.chipset >= 0xc0 ? CtxDmaForm::Gf100 : CtxDmaForm::Nv50;
    case NvEvoFamily::Evo2: return CtxDmaForm::Gf119;
    case NvEvoFamily::NvDisplay: return CtxDmaForm::Gv100;
    default: return CtxDmaForm::None;
  }
}

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

}  // namespace

uint32_t nv_evo_ramht_context(const NvEvoChip& chip, uint32_t object, uint32_t user) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: return (object << 10) | (user << 28) | user;
    case NvEvoFamily::Evo2: return (object << 9) | (user << 27) | 1u;
    case NvEvoFamily::NvDisplay: return (object << 9) | (user << 25) | kNvEvoClientId;
    default: return 0;
  }
}

NvEvoStatus nv_evo_encode_ctxdma(const NvEvoChip& chip, const NvEvoCtxDma& dma, ArrayView<uint32_t> words) {
  const CtxDmaForm form = form_of(chip);
  if (form == CtxDmaForm::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (words.size() < 6 || dma.start > dma.limit) [[unlikely]] return NvEvoStatus::BadArgument;

  switch (form) {
    case CtxDmaForm::Nv50:
    case CtxDmaForm::Gf100: {
      // 40-bit addresses: word 3 holds bits 39:32 of limit (<< 24) and of start.
      if (dma.limit >> 40) [[unlikely]] return NvEvoStatus::BadArgument;
      uint32_t target;
      switch (dma.memory) {
        case NvEvoMemory::Vm: target = 0x00000; break;
        case NvEvoMemory::Vram: target = 0x10000; break;
        case NvEvoMemory::SysCoherent: target = 0x20000; break;
        case NvEvoMemory::SysNonCoherent: target = 0x30000; break;
        default: return NvEvoStatus::BadArgument;
      }
      const uint32_t access = dma.read_only ? 0x40000u : 0x80000u;
      uint32_t flags0 = (uint32_t{dma.kind} << 22) | (uint32_t{dma.privilege & 3u} << 20) | target | access | kNvEvoCtxDmaClass;
      uint32_t flags5;
      if (form == CtxDmaForm::Nv50) {
        flags0 |= uint32_t{dma.compression & 3u} << 29;
        flags5 = uint32_t{dma.partition} << 16;
      } else {
        // GF100: no compression field; flags5 is 2 for a non-VM ctxdma and 0 for a VM one (meaning unknown, 6.5).
        flags5 = (dma.memory == NvEvoMemory::Vm ? 0u : 2u) << 16;
      }
      words[0] = flags0;
      words[1] = lo32(dma.limit);
      words[2] = lo32(dma.start);
      words[3] = ((hi32(dma.limit) & 0xffu) << 24) | (hi32(dma.start) & 0xffu);
      words[4] = 0;
      words[5] = flags5;
      return NvEvoStatus::Ok;
    }
    case CtxDmaForm::Gf119: {
      // Only VRAM targets (6.5); start >> 8 and limit >> 8 must fit 32 bits.
      if (dma.memory != NvEvoMemory::Vram) [[unlikely]] return NvEvoStatus::Unsupported;
      if (dma.limit >> 40) [[unlikely]] return NvEvoStatus::BadArgument;
      words[0] = (uint32_t{dma.kind} << 20) | (uint32_t{dma.small_pages} << 6) | 9u;
      words[1] = static_cast<uint32_t>(dma.start >> 8);
      words[2] = static_cast<uint32_t>(dma.limit >> 8);
      words[3] = 0;
      words[4] = 0;
      words[5] = 0;
      return NvEvoStatus::Ok;
    }
    case CtxDmaForm::Gv100: {
      // 47-bit addresses stored >> 8: word 1/3 bits 39:8, word 2/4 bits 6:0 = address bits 46:40. Target codes follow the manual
      // (2 non-coherent PCI, 3 coherent PCI; Linux has them swapped, 6.5).
      if (dma.memory == NvEvoMemory::Vm) [[unlikely]] return NvEvoStatus::Unsupported;
      if (dma.limit >> 47) [[unlikely]] return NvEvoStatus::BadArgument;
      const uint32_t target = nv_evo_push_target(dma.memory);
      uint32_t flags0 = target | (dma.read_only ? 0u : 0x4u);
      if (dma.small_pages) flags0 |= 0x40u;
      if (dma.kind != 0) flags0 |= 0x100000u;
      const uint64_t start = dma.start >> 8, limit = dma.limit >> 8;
      words[0] = flags0;
      words[1] = lo32(start);
      words[2] = hi32(start) & 0x7fu;
      words[3] = lo32(limit);
      words[4] = hi32(limit) & 0x7fu;
      return NvEvoStatus::Ok;
    }
    case CtxDmaForm::None: break;
  }
  return NvEvoStatus::Unsupported;
}

NvEvoCtxDma nv_evo_framebuffer_ctxdma(const NvEvoChip& chip, uint64_t vram_bytes, uint8_t kind) {
  NvEvoCtxDma dma;
  dma.memory = NvEvoMemory::Vram;
  dma.start = 0;
  dma.limit = vram_bytes ? vram_bytes - 1 : 0;
  dma.partition = 1;   // 256 bytes
  // Below 0x80 (G80) the partition only; later chips add the memory kind. GF119 and later use large pages (6.5).
  dma.kind = chip.chipset < 0x80 ? 0 : kind;
  dma.small_pages = chip.chipset < 0xd0;
  return dma;
}

NvEvoStatus NvEvoInstance::reset() {
  if (words_.size() != kNvEvoInstanceBytes / 4) [[unlikely]] return NvEvoStatus::BadArgument;
  if (form_of(chip_) == CtxDmaForm::None) [[unlikely]] return NvEvoStatus::Unsupported;
  words_.first(nv_evo_ramht_bytes(chip_) / 4).fill(0);
  next_ = first_object();
  ready_ = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoInstance::create_ctxdma(const NvEvoCtxDma& dma, uint32_t& object) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t align = object_alignment();
  const uint32_t at = (next_ + align - 1) & ~(align - 1);
  constexpr uint32_t kObjectBytes = 24;
  if (at > kNvEvoInstanceBytes - kObjectBytes) [[unlikely]] return NvEvoStatus::NoSpace;
  const NvEvoStatus status = nv_evo_encode_ctxdma(chip_, dma, words_.subview(at / 4, kObjectBytes / 4));
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  object = at;
  next_ = at + kObjectBytes;
  return NvEvoStatus::Ok;
}

bool NvEvoInstance::belongs_to(uint32_t entry, uint32_t handle, uint32_t user) const {
  if (words_[entry * 2] != handle) return false;
  const uint32_t ctx = words_[entry * 2 + 1];
  switch (chip_.family) {
    case NvEvoFamily::Evo1: return (ctx >> 28) == user;
    case NvEvoFamily::Evo2: return (ctx >> 27) == user;
    case NvEvoFamily::NvDisplay: return (ctx >> 25) == user;
    default: return false;
  }
}

NvEvoStatus NvEvoInstance::bind(uint32_t handle, uint32_t user, uint32_t object) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  if (handle == 0 || object < first_object() || object >= next_) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t entries = nv_evo_ramht_entries(chip_);
  const uint32_t bits = static_cast<uint32_t>(__builtin_ctz(entries));
  const uint32_t start = nv_evo_ramht_hash(handle, user, bits);
  uint32_t at = start;
  do {
    if (words_[at * 2 + 1] == 0) {
      words_[at * 2] = handle;
      words_[at * 2 + 1] = nv_evo_ramht_context(chip_, object, user);
      return NvEvoStatus::Ok;
    }
    if (belongs_to(at, handle, user)) [[unlikely]] return NvEvoStatus::BadArgument;
    at = (at + 1) & (entries - 1);
  } while (at != start);
  return NvEvoStatus::NoSpace;
}

Optional<uint32_t> NvEvoInstance::lookup(uint32_t handle, uint32_t user) const {
  if (!ready_ || handle == 0) return {};
  const uint32_t entries = nv_evo_ramht_entries(chip_);
  const uint32_t bits = static_cast<uint32_t>(__builtin_ctz(entries));
  const uint32_t start = nv_evo_ramht_hash(handle, user, bits);
  uint32_t at = start;
  do {
    if (words_[at * 2 + 1] == 0) return {};   // an empty entry ends the probe sequence
    if (belongs_to(at, handle, user)) return at;
    at = (at + 1) & (entries - 1);
  } while (at != start);
  return {};
}

Optional<uint32_t> NvEvoInstance::context(uint32_t handle, uint32_t user) const {
  const Optional<uint32_t> entry = lookup(handle, user);
  if (!entry.has_value()) return {};
  return words_[*entry * 2 + 1];
}

void nv_evo_core_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> notifier) {
  if (chip.family == NvEvoFamily::NvDisplay) {
    notifier.first(4).fill(0);   // status NOT_BEGUN (0) and words 1 to 3 zeroed
  } else {
    notifier[0] = 0;
  }
}

bool nv_evo_core_notifier_done(const NvEvoChip& chip, ArrayView<const uint32_t> notifier) {
  if (chip.family == NvEvoFamily::NvDisplay) return (notifier[0] >> 30) == 2u;   // FINISHED
  return (notifier[0] & 1u) != 0;                                                // DONE
}

uint32_t nv_evo_caps_done_word(const NvEvoChip& chip) {
  switch (chip.head_layout) {
    case NvEvoHeadLayout::L507d:
    case NvEvoHeadLayout::L827d: return 1;   // CAPABILITIES_1 (NOTIFIER_1 and NOTIFIER_2)
    case NvEvoHeadLayout::L907d:
    case NvEvoHeadLayout::L917d: return 4;   // CAPABILITIES_4 (NOTIFIER_3)
    default: return 0;
  }
}

uint32_t nv_evo_core_notifier_words(const NvEvoChip& chip) {
  if (chip.family == NvEvoFamily::NvDisplay) return 4;
  if (chip.family == NvEvoFamily::Evo2) return 0x150;
  return chip.classes.core == 0x857d || chip.classes.core == 0x887d ? 0x124u : 0x54u;   // NOTIFIER_2 on 857d and 887d, NOTIFIER_1 before
}

void nv_evo_flip_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> notifier) {
  if (chip.family == NvEvoFamily::NvDisplay) {
    notifier.first(4).fill(0);
  } else {
    notifier[0] = 0;
  }
}

NvEvoNotifierStatus nv_evo_flip_notifier_status(ArrayView<const uint32_t> notifier) {
  // Both formats keep the status in bits 31:30 of word 0 (BASE_NOTIFIER_1 and NV_DISP_NOTIFIER).
  return static_cast<NvEvoNotifierStatus>(notifier[0] >> 30);
}

uint32_t nv_evo_flip_notifier_count(const NvEvoChip& chip, ArrayView<const uint32_t> notifier) {
  return chip.family == NvEvoFamily::NvDisplay ? notifier[0] & 0xffu : notifier[0] & 0xffffu;
}

}  // namespace hardware::nv_evo
