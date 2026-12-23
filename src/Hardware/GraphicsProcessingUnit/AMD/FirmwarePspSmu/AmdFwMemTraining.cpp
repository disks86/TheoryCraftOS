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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwMemTraining.hpp"

namespace hardware::amd_fw {

uint32_t memory_training_operations(uint32_t requested, const TrainingCacheState& state) {
  uint32_t ops = requested & (kTrainLong | kTrainSave | kTrainRestore | kTrainShort);
  // The rules of 8.11 in their order; each may add what the next one tests. Written as masks: every condition is a cheap bool.
  ops |= (ops & kTrainShort) ? kTrainRestore : 0u;
  ops |= ((ops & kTrainRestore) && !state.cache_signature_valid) ? kTrainSave : 0u;
  ops |= (state.p2c_header_valid && !state.p2c_matches_cache) ? kTrainSave : 0u;
  ops |= ((ops & kTrainSave) && !state.p2c_header_valid) ? kTrainLong : 0u;
  if (ops & kTrainLong) ops = (ops & ~kTrainShort) | kTrainSave;
  return ops;
}

PspStatus AmdFwMemoryTraining::run(uint64_t area_offset, uint32_t operations, ByteView cache) {
  failed_step_ = TrainingStep::None;
  const uint32_t ops = operations & (kTrainLong | kTrainSave | kTrainRestore | kTrainShort);
  if (ops == 0) return PspStatus::Ok;
  const uint64_t vram = device_.vram_bytes();
  const bool needs_cache = (ops & (kTrainSave | kTrainRestore)) != 0;
  const uint64_t data_end = kGddr6TrainingDataOffset + kGddr6TrainingDataBytes;
  if ((area_offset & (kPspPrivateBufferBytes - 1)) != 0 || area_offset > vram || vram - area_offset < data_end ||
      (needs_cache && cache.size() < kGddr6TrainingDataBytes) || ((ops & kTrainLong) && vram < kTrainingBistBytes)) [[unlikely]]
    return fail(TrainingStep::Arguments, PspStatus::BadArgument);
  const uint64_t data_offset = area_offset + kGddr6TrainingDataOffset;
  const bool long_train = (ops & kTrainLong) != 0;
  const bool short_train = !long_train && (ops & kTrainShort) != 0;

  // RESTORE: the PSP trains from the cached data (short training).
  if (!long_train && (ops & kTrainRestore)) {
    if (!vram_.write_vram(data_offset, ConstByteView(cache).first(kGddr6TrainingDataBytes))) [[unlikely]]
      return fail(TrainingStep::Restore, PspStatus::BadArgument);
    device_.hdp_flush();
  }

  if (long_train) {
    GpuBuffer saved;
    if (!device_.allocate(kTrainingBistBytes, 0x1000, Placement::Gtt, &saved)) [[unlikely]]
      return fail(TrainingStep::BistSave, PspStatus::NoMemory);
    if (saved.cpu.size() < kTrainingBistBytes || !vram_.read_vram(0, saved.cpu.first(kTrainingBistBytes))) [[unlikely]] {
      device_.release(saved);
      return fail(TrainingStep::BistSave, PspStatus::BadArgument);
    }
    const PspStatus trained = psp_.memory_training_command(area_offset, true);
    // The BIST overwrote the saved range whatever the training answered: it is written back in every case.
    const bool restored = vram_.write_vram(0, ConstByteView(saved.cpu).first(kTrainingBistBytes));
    device_.release(saved);
    if (trained != PspStatus::Ok) [[unlikely]] return fail(TrainingStep::Command, trained);
    if (!restored) [[unlikely]] return fail(TrainingStep::BistRestore, PspStatus::BadArgument);
  } else if (short_train) {
    const PspStatus trained = psp_.memory_training_command(area_offset, false);
    if (trained != PspStatus::Ok) [[unlikely]] return fail(TrainingStep::Command, trained);
  }

  // SAVE: keep what the PSP wrote for the next (short) training.
  if (ops & kTrainSave) {
    device_.hdp_invalidate();
    if (!vram_.read_vram(data_offset, cache.first(kGddr6TrainingDataBytes))) [[unlikely]] return fail(TrainingStep::Save, PspStatus::BadArgument);
  }
  return PspStatus::Ok;
}

}  // namespace hardware::amd_fw
