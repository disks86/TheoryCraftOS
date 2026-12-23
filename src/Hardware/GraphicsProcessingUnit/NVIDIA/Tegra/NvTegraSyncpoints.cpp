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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSyncpoints.hpp"

namespace hardware::nv_tegra {

bool NvTegraSyncpoints::configure(const Config& config) {
  if (!config.soc || !config.sync) [[unlikely]] return false;
  const uint32_t total = config.soc->syncpoints;
  if (config.first > total || config.count > total - config.first || config.count == 0) [[unlikely]] return false;
  if (config.lines == 0 || config.lines > kMaxSyncpointLines) [[unlikely]] return false;
  soc_ = config.soc;
  layout_ = host1x_layout(*config.soc);
  sync_ = config.sync;
  hypervisor_ = config.soc->wide() ? config.hypervisor : nullptr;
  first_ = config.first;
  count_ = config.count;
  words_ = total / 32;
  lines_ = config.lines;
  bases_ = config.soc->syncpoint_bases < kMaxSyncpointBases ? config.soc->syncpoint_bases : kMaxSyncpointBases;
  saved_valid_ = false;
  bases_used_ = 0;
  for (uint32_t id = 0; id < kMaxSyncpoints; ++id) {
    flags_[id] = 0;
    max_[id] = 0;
    saved_[id] = 0;
  }
  for (Pending& pending : pending_) pending.bits = 0;
  // HW01/02: the boot loader's DCs increment 26 and 27 at every vblank until the DCs are reset (6.4, 16).
  if (soc_->reserves_vblank_syncpoints) {
    for (uint32_t pipe = 0; pipe < 2; ++pipe) {
      const uint32_t id = kVblankSyncpointFirst + pipe;
      if (owns(id)) flags_[id] |= kReserved;
    }
  }
  return true;
}

uint32_t NvTegraSyncpoints::owned_mask(uint32_t word) const {
  const uint64_t low = uint64_t{word} * 32, high = low + 32;
  const uint64_t first = first_, end = uint64_t{first_} + count_;
  const uint64_t from = first > low ? first : low, to = end < high ? end : high;
  if (from >= to) return 0;
  const uint32_t bits = static_cast<uint32_t>(to - from);
  const uint32_t mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
  return mask << (from - low);
}

void NvTegraSyncpoints::initialize_hardware() {
  // Step 4 (HW08+): spread the syncpoints over the interrupt lines, 64 to a line in turn.
  if (layout_.intr_dest_base != kNoRegister) {
    for (uint32_t id = first_; id - first_ < count_; ++id) sync_->write32(layout_.intr_dest(id), (id / 64) % lines_);
  }
  // Step 5: every threshold interrupt off, every status bit cleared.
  for (uint32_t word = 0; word < words_; ++word) {
    const uint32_t mask = owned_mask(word);
    if (mask == 0) continue;
    sync_->write32(layout_.int_disable(word), mask);
    sync_->write32(layout_.int_status(word), mask);
    __atomic_store_n(&pending_[word].bits, 0u, __ATOMIC_RELEASE);
  }
  // Step 6: the values. The first time the saved copy is what the hardware holds (the boot loader's engines may have counted).
  for (uint32_t id = first_; id - first_ < count_; ++id) {
    if (!saved_valid_) saved_[id] = sync_->read32(layout_.syncpt(id));
    if (layout_.ch_app_base != kNoRegister) sync_->write32(layout_.ch_app(id), kChAppNone);   // no channel may increment it until reassigned
    sync_->write32(layout_.syncpt(id), saved_[id]);
    if (!saved_valid_ || syncpoint_reached(saved_[id], __atomic_load_n(&max_[id], __ATOMIC_ACQUIRE))) __atomic_store_n(&max_[id], saved_[id], __ATOMIC_RELEASE);
  }
  if (layout_.base_registers != kNoRegister) {
    for (uint32_t base = 0; base < bases_; ++base) {
      if (!saved_valid_) saved_bases_[base] = sync_->read32(layout_.syncpt_base_register(base));
      sync_->write32(layout_.syncpt_base_register(base), saved_bases_[base]);
    }
  }
  saved_valid_ = true;
  if (hypervisor_ && layout_.syncpt_prot_en != kNoRegister) hypervisor_->write32(layout_.syncpt_prot_en, kSyncptProtEnChEn);
}

void NvTegraSyncpoints::save() {
  for (uint32_t word = 0; word < words_; ++word) {
    const uint32_t mask = owned_mask(word);
    if (mask == 0) continue;
    sync_->write32(layout_.int_disable(word), mask);
    sync_->write32(layout_.int_status(word), mask);
  }
  for (uint32_t id = first_; id - first_ < count_; ++id) saved_[id] = sync_->read32(layout_.syncpt(id));
  if (layout_.base_registers != kNoRegister) {
    for (uint32_t base = 0; base < bases_; ++base) saved_bases_[base] = sync_->read32(layout_.syncpt_base_register(base));
  }
  saved_valid_ = true;
}

Optional<uint32_t> NvTegraSyncpoints::allocate() {
  for (uint32_t id = first_; id - first_ < count_; ++id) {
    if (id == 0) continue;   // syncpoint 0 is never handed out (6.4)
    if (flags_[id] & (kAllocated | kReserved)) continue;
    flags_[id] = kAllocated;
    return id;
  }
  return Optional<uint32_t>();
}

void NvTegraSyncpoints::free(uint32_t id) {
  if (!allocated(id)) [[unlikely]] return;
  disarm(id);
  // The increments counted in the max for cancelled jobs will never come: the next owner starts from the value the hardware holds.
  __atomic_store_n(&max_[id], read(id), __ATOMIC_RELEASE);
  flags_[id] = static_cast<uint8_t>(flags_[id] & ~(kAllocated | kLocked));
}

void NvTegraSyncpoints::lock(uint32_t id) {
  if (allocated(id)) flags_[id] |= kLocked;
}

void NvTegraSyncpoints::release_vblank_reservation(uint32_t pipe) {
  const uint32_t id = kVblankSyncpointFirst + pipe;
  if (pipe < 2 && owns(id)) flags_[id] = static_cast<uint8_t>(flags_[id] & ~kReserved);
}

Optional<uint32_t> NvTegraSyncpoints::allocate_base() {
  for (uint32_t base = 0; base < bases_; ++base) {
    if (bases_used_ & (uint64_t{1} << base)) continue;
    bases_used_ |= uint64_t{1} << base;
    return base;
  }
  return Optional<uint32_t>();
}

void NvTegraSyncpoints::free_base(uint32_t base) {
  if (base < bases_) bases_used_ &= ~(uint64_t{1} << base);
}

uint32_t NvTegraSyncpoints::read(uint32_t id) {
  if (!owns(id)) [[unlikely]] return 0;
  return sync_->read32(layout_.syncpt(id));
}

uint32_t NvTegraSyncpoints::add_to_max(uint32_t id, uint32_t increments) {
  if (!owns(id)) [[unlikely]] return 0;
  return __atomic_add_fetch(&max_[id], increments, __ATOMIC_ACQ_REL);
}

void NvTegraSyncpoints::cpu_increment(uint32_t id) {
  if (!owns(id)) [[unlikely]] return;
  (void)__atomic_add_fetch(&max_[id], 1u, __ATOMIC_ACQ_REL);
  sync_->write32(layout_.cpu_incr(id / 32), 1u << (id % 32));
}

void NvTegraSyncpoints::cpu_increment_counted(uint32_t id) {
  if (!owns(id)) [[unlikely]] return;
  sync_->write32(layout_.cpu_incr(id / 32), 1u << (id % 32));
}

bool NvTegraSyncpoints::arm(uint32_t id, uint32_t threshold) {
  if (!owns(id)) [[unlikely]] return true;   // (nothing to wait for that this OS could see)
  sync_->write32(layout_.int_thresh(id), threshold);
  sync_->write32(layout_.int_enable(id / 32), 1u << (id % 32));
  // Reached before the interrupt was on: it may never fire (14.1, "handle it directly").
  if (!reached(id, threshold)) return false;
  disarm(id);
  return true;
}

void NvTegraSyncpoints::disarm(uint32_t id) {
  if (!owns(id)) [[unlikely]] return;
  const uint32_t bit = 1u << (id % 32);
  sync_->write32(layout_.int_disable(id / 32), bit);
  sync_->write32(layout_.int_status(id / 32), bit);
}

bool NvTegraSyncpoints::line_serves(uint32_t line, uint32_t word) const {
  if (line >= lines_ || word >= words_) return false;
  // Tegra186/194 have one line, and their status array is read a word at a time (14.1): every word.
  if (soc_->revision == NvTegraHost1xRevision::Hw06 || soc_->revision == NvTegraHost1xRevision::Hw07) return line == 0;
  // Otherwise line k serves the word pairs (2m, 2m + 1) with m = k, k + lines, k + 2 lines, ...
  return (word / 2) % lines_ == line;
}

bool NvTegraSyncpoints::service_word(uint32_t word) {
  const uint32_t mask = owned_mask(word);
  if (mask == 0) return false;
  const uint32_t status = sync_->read32(layout_.int_status(word)) & mask;
  if (status == 0) return false;
  sync_->write32(layout_.int_disable(word), status);
  sync_->write32(layout_.int_status(word), status);
  __atomic_fetch_or(&pending_[word].bits, status, __ATOMIC_ACQ_REL);
  return true;
}

bool NvTegraSyncpoints::service_line(uint32_t line) {
  bool handled = false;
  for (uint32_t word = 0; word < words_; ++word) {
    if (line_serves(line, word)) handled |= service_word(word);
  }
  return handled;
}

bool NvTegraSyncpoints::service_all() {
  bool handled = false;
  for (uint32_t word = 0; word < words_; ++word) handled |= service_word(word);
  return handled;
}

}  // namespace hardware::nv_tegra
