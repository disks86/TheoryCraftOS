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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRlc.hpp"

namespace hardware::amd_evergreen {
namespace {

// Little-endian dword i of `out` (the GPU's byte order); the caller has checked the size.
void put(ByteView out, uint64_t index, uint32_t value) {
  ByteView w = out.subview(index * 4, 4);
  w[0] = static_cast<uint8_t>(value);
  w[1] = static_cast<uint8_t>(value >> 8);
  w[2] = static_cast<uint8_t>(value >> 16);
  w[3] = static_cast<uint8_t>(value >> 24);
}

uint64_t pairs_of(uint64_t n) { return (n + 1) / 2; }

}  // namespace

ArrayView<const uint32_t> rlc_save_restore_list(const AmdEvergreenChip& chip) {
  if (chip.fusion()) return tables::kSumoRlcSaveRestoreRegisterList;
  if (chip.is(Family::Aruba)) return tables::kTnRlcSaveRestoreRegisterList;
  return {};
}

ArrayView<const tables::ClearExtent> rlc_clear_state_extents(const AmdEvergreenChip& chip) {
  if (chip.fusion()) return tables::kEvergreenCsData;
  if (chip.is(Family::Aruba)) return tables::kCaymanCsData;
  return {};
}

uint64_t save_restore_buffer_bytes(ArrayView<const uint32_t> registers) { return (3 * pairs_of(registers.size()) + 1) * 4; }

bool build_save_restore_buffer(ArrayView<const uint32_t> registers, ByteView out) {
  if (registers.empty() || out.size() < save_restore_buffer_bytes(registers)) [[unlikely]] return false;
  const uint64_t pairs = pairs_of(registers.size());
  for (uint64_t k = 0; k < pairs; ++k) {
    const uint32_t low = registers[2 * k] >> 2;
    const uint32_t high = 2 * k + 1 < registers.size() ? registers[2 * k + 1] >> 2 : 0;
    put(out, 3 * k, (high << 16) | (low & 0xFFFF));
  }
  put(out, 3 * pairs, 0);
  return true;
}

uint64_t clear_state_buffer_bytes(ArrayView<const tables::ClearExtent> extents) {
  uint64_t dwords = 3 * extents.size() + 2;
  for (const tables::ClearExtent& e : extents) dwords += e.count;
  return dwords * 4;
}

bool build_clear_state_buffer(ArrayView<const tables::ClearExtent> extents, uint64_t gpu_address, ByteView out) {
  if (extents.empty() || out.size() < clear_state_buffer_bytes(extents)) [[unlikely]] return false;
  const uint64_t data_start = 3 * extents.size() + 2;
  const uint64_t total = clear_state_buffer_bytes(extents);
  if (gpu_address > UINT64_MAX - total) [[unlikely]] return false;
  const uint64_t data_address = gpu_address + data_start * 4;
  const uint32_t upper = static_cast<uint32_t>(data_address >> 32);
  // Every extent's values are reached through the one upper half of dword 0.
  if (((gpu_address + total - 1) >> 32) != upper) [[unlikely]] return false;
  put(out, 0, upper);
  uint64_t values_at = data_start;
  for (uint64_t k = 0; k < extents.size(); ++k) {
    const tables::ClearExtent& e = extents[k];
    if (e.values == nullptr || e.count == 0) [[unlikely]] return false;
    put(out, 1 + 3 * k, static_cast<uint32_t>(gpu_address + values_at * 4));
    put(out, 2 + 3 * k, e.first);
    put(out, 3 + 3 * k, 0x08000000u | (e.count * 4));
    const ArrayView<const uint32_t> values(e.values, e.count);
    for (uint64_t i = 0; i < values.size(); ++i) put(out, values_at + i, values[i]);
    values_at += e.count;
  }
  put(out, 1 + 3 * extents.size(), 0x00000001);
  return true;
}

bool AmdEvergreenRlcBuffers::create(const AmdEvergreenChip& chip, allocators::IAllocator& allocator, GpuAddressOf gpu_address_of,
                                    const void* context) {
  release();
  const ArrayView<const uint32_t> list = rlc_save_restore_list(chip);
  const ArrayView<const tables::ClearExtent> extents = rlc_clear_state_extents(chip);
  if (list.empty() || extents.empty() || gpu_address_of == nullptr) [[unlikely]] return false;
  if (!save_restore_.allocate(allocator, save_restore_buffer_bytes(list), 4096)) [[unlikely]] return false;
  if (!clear_state_.allocate(allocator, clear_state_buffer_bytes(extents), 4096)) [[unlikely]] {
    release();
    return false;
  }
  addresses_.save_restore = gpu_address_of(context, save_restore_);
  addresses_.clear_state = gpu_address_of(context, clear_state_);
  if (!build_save_restore_buffer(list, save_restore_.view()) ||
      !build_clear_state_buffer(extents, addresses_.clear_state, clear_state_.view())) [[unlikely]] {
    release();
    return false;
  }
  save_restore_.clean();
  clear_state_.clean();
  return true;
}

void AmdEvergreenRlcBuffers::release() {
  save_restore_.release();
  clear_state_.release();
  addresses_ = RlcBufferAddresses{};
}

}  // namespace hardware::amd_evergreen
