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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlcBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

uint64_t page_round(uint64_t bytes) { return (bytes + kPageBytes - 1) & ~(kPageBytes - 1); }

}  // namespace

const char* rlc_buffer_status_name(RlcBufferStatus status) {
  switch (status) {
    case RlcBufferStatus::Ready: return "ready";
    case RlcBufferStatus::NoMemory: return "out of memory";
    case RlcBufferStatus::NoFirmware: return "CP firmware missing";
    case RlcBufferStatus::BadJumpTable: return "jump table outside its image";
  }
  return "?";
}

uint32_t cp_table_images(Chip chip, FirmwareKind (&out)[5]) {
  if (chip_info(chip).generation != Generation::Gfx7) return 0;
  out[0] = FirmwareKind::Ce;
  out[1] = FirmwareKind::Pfp;
  out[2] = FirmwareKind::Me;
  out[3] = FirmwareKind::Mec;
  if (chip == Chip::Kaveri) {
    out[4] = FirmwareKind::Mec2;
    return 5;
  }
  return 4;
}

uint32_t rlc_always_on_cu_mask(const GfxConfig& config, const ChipInfo& info) {
  uint32_t mask = 0;
  const uint32_t ses = info.geometry.shader_engines < kMaxShaderEngines ? info.geometry.shader_engines : kMaxShaderEngines;
  const uint32_t shs = info.geometry.shs_per_se < kMaxShPerSe ? info.geometry.shs_per_se : kMaxShPerSe;
  for (uint32_t se = 0; se < ses; ++se) {
    for (uint32_t sh = 0; sh < shs; ++sh) {
      // The register holds SEs 0 and 1 only (bit SE * 16 + SH * 8): the APUs that gate have one SE; on Hawaii's SEs 2 and 3 the formula
      // leaves the register (status file).
      if (se * 16 + sh * 8 >= 32) continue;
      // The first two active CUs: clear the lowest set bit twice.
      uint32_t cus = config.active_cus[se][sh] & 0xFF;
      uint32_t kept = 0;
      for (uint32_t n = 0; n < kRlcAlwaysOnCusPerSh && cus != 0; ++n) {
        const uint32_t lowest = cus & (0u - cus);
        kept |= lowest;
        cus &= cus - 1;
      }
      mask |= kept << (se * 16 + sh * 8);
    }
  }
  return mask;
}

bool AmdSiRlcBuffers::place(allocators::IAllocator& allocator, AmdSiGart& gart, uint64_t bytes, driver::DmaBuffer* buffer, uint64_t* gpu) {
  const uint64_t rounded = page_round(bytes);
  if (!buffer->allocate(allocator, rounded, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  const Optional<uint64_t> address = gart.map_buffer(driver::dma_bus_address(buffer->view().data()), rounded, true);
  if (!address.has_value()) [[unlikely]] {
    buffer->release();
    return false;
  }
  *gpu = address.value();
  return true;
}

RlcBufferStatus AmdSiRlcBuffers::create(allocators::IAllocator& allocator, AmdSiGart& gart, const AmdSiFirmware& firmware) {
  destroy();
  const Generation generation = chip_info(chip_).generation;
  // Check the CP images first: nothing is allocated for a table that cannot be built.
  FirmwareKind kinds[5] = {};
  const uint32_t images = cp_table_images(chip_, kinds);
  uint64_t table_words = 0;
  for (uint32_t i = 0; i < images; ++i) {
    const AmdSiFirmwareImage& image = firmware.image(kinds[i]);
    if (!image.present()) [[unlikely]] return RlcBufferStatus::NoFirmware;
    if (image.jump_table_offset() > image.word_count() || image.jump_table_words() > image.word_count() - image.jump_table_offset()) [[unlikely]] {
      return RlcBufferStatus::BadJumpTable;
    }
    table_words += image.jump_table_words();
  }
  gart_ = &gart;   // so that destroy() gives back what was placed when a later step fails
  // Save/restore list.
  const ArrayView<const uint32_t> list = rlc_save_restore_list(chip_);
  if (list.size() != 0) {
    if (!place(allocator, gart, list.size() * 4, &save_restore_, &save_restore_gpu_)) [[unlikely]] {
      destroy();
      return RlcBufferStatus::NoMemory;
    }
    uint32_t at = 0;
    for (const uint32_t word : list) {
      store_device_word(save_restore_.view(), at, word);
      at += 4;
    }
    save_restore_words_ = static_cast<uint32_t>(list.size());
  }
  // Clear-state buffer (7.12), built in a heap list first.
  const uint32_t words = clear_state_words(generation);
  List<uint32_t> state(allocator);
  if (!state.resize(words)) [[unlikely]] {
    destroy();
    return RlcBufferStatus::NoMemory;
  }
  AmdSiPm4Writer writer(generation, state.view());
  emit_clear_state(writer, chip_);
  if (!writer.ok() || writer.position() != words) [[unlikely]] {
    destroy();
    return RlcBufferStatus::NoMemory;
  }
  const uint32_t data_offset = generation == Generation::Gfx6 ? kGfx6ClearStateDataOffset : 0;
  if (!place(allocator, gart, uint64_t{data_offset} + uint64_t{words} * 4, &clear_state_, &clear_state_gpu_)) [[unlikely]] {
    destroy();
    return RlcBufferStatus::NoMemory;
  }
  clear_state_bytes_ = words * 4;
  uint32_t at = data_offset;
  for (const uint32_t word : writer.written()) {
    store_device_word(clear_state_.view(), at, word);
    at += 4;
  }
  if (generation == Generation::Gfx6) {
    const uint64_t data = clear_state_gpu_ + data_offset;
    store_device_word(clear_state_.view(), 0, static_cast<uint32_t>(data >> 32));
    store_device_word(clear_state_.view(), 4, static_cast<uint32_t>(data));
    store_device_word(clear_state_.view(), 8, clear_state_bytes_);
  }
  // CP table (GFX7): the jump tables in order.
  if (images != 0) {
    if (!place(allocator, gart, table_words * 4, &cp_table_, &cp_table_gpu_)) [[unlikely]] {
      destroy();
      return RlcBufferStatus::NoMemory;
    }
    uint32_t out = 0;
    for (uint32_t i = 0; i < images; ++i) {
      const AmdSiFirmwareImage& image = firmware.image(kinds[i]);
      for (uint32_t w = 0; w < image.jump_table_words(); ++w) {
        store_device_word(cp_table_.view(), out, image.word(image.jump_table_offset() + w));
        out += 4;
      }
    }
    cp_table_words_ = static_cast<uint32_t>(table_words);
  }
  return RlcBufferStatus::Ready;
}

void AmdSiRlcBuffers::destroy() {
  if (!gart_) return;
  if (save_restore_gpu_ != 0) (void)gart_->unmap_buffer(save_restore_gpu_);
  if (clear_state_gpu_ != 0) (void)gart_->unmap_buffer(clear_state_gpu_);
  if (cp_table_gpu_ != 0) (void)gart_->unmap_buffer(cp_table_gpu_);
  save_restore_.release();
  clear_state_.release();
  cp_table_.release();
  save_restore_gpu_ = clear_state_gpu_ = cp_table_gpu_ = 0;
  save_restore_words_ = clear_state_bytes_ = cp_table_words_ = 0;
  gart_ = nullptr;
}

uint64_t AmdSiRlcBuffers::clear_state_data_gpu() const {
  if (clear_state_gpu_ == 0) return 0;
  return clear_state_gpu_ + (chip_info(chip_).generation == Generation::Gfx6 ? kGfx6ClearStateDataOffset : 0);
}

void AmdSiRlcBuffers::program(AmdSiRegisterAccess& access) const {
  if (!gart_) [[unlikely]] return;
  if (chip_info(chip_).generation == Generation::Gfx6) {
    if (save_restore_gpu_ != 0) access.write(g6::kRlcSaveAndRestoreBase, static_cast<uint32_t>(save_restore_gpu_ >> 8));
    access.write(g6::kRlcClearStateRestoreBase, static_cast<uint32_t>(clear_state_gpu_ >> 8));
    return;
  }
  if (save_restore_gpu_ != 0) {
    // 15.3 GFX7: the list into scratch RAM, then the buffer.
    access.write(g7::kRlcGpmScratchAddr, kRlcScratchSaveRestore);
    const ArrayView<const uint32_t> list = rlc_save_restore_list(chip_);
    for (const uint32_t word : list) access.write(g7::kRlcGpmScratchData, word);
    access.write(g7::kRlcSaveAndRestoreBase, static_cast<uint32_t>(save_restore_gpu_ >> 8));
  }
  access.write(g7::kRlcGpmScratchAddr, kRlcScratchClearState);
  access.write(g7::kRlcGpmScratchData, static_cast<uint32_t>(clear_state_gpu_ >> 32));
  access.write(g7::kRlcGpmScratchData, static_cast<uint32_t>(clear_state_gpu_));
  access.write(g7::kRlcGpmScratchData, clear_state_bytes_);
  if (cp_table_gpu_ != 0) access.write(g7::kRlcCpTableRestore, static_cast<uint32_t>(cp_table_gpu_ >> 8));
}

void AmdSiRlcBuffers::program_gating_setup(AmdSiRegisterAccess& access, const ChipInfo& info, const GfxConfig& config) {
  if (info.generation != Generation::Gfx7) return;
  (void)access.update(g7::kCpRbWptrPollCntl, g7::kCpRbWptrPollCntl_IdlePollCount.mask(), g7::kCpRbWptrPollCntl_IdlePollCount.place(kRlcIdlePollCount));
  access.write(g7::kRlcPgDelay, kRlcPgDelayValue);
  (void)access.update(g7::kRlcPgDelay2, 0xFF, kRlcPgDelay2Low);
  access.write(g7::kRlcPgAoCuMask, rlc_always_on_cu_mask(config, info));
  (void)access.update(g7::kRlcMaxPgCu, g7::kRlcMaxPgCu_MaxPuCu.mask(), g7::kRlcMaxPgCu_MaxPuCu.place(config.active_cu_count));
}

}  // namespace hardware::amd_si
