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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"

namespace hardware::mali_valhall_jm::counters {

ArrayView<const CounterName> names(CounterLayout layout, Block block) {
  const bool g77 = layout == CounterLayout::G77;
  switch (block) {
    case Block::FrontEnd:
      return g77 ? ArrayView<const CounterName>(kG77FrontEnd, kG77FrontEndCount) : ArrayView<const CounterName>(kG78FrontEnd, kG78FrontEndCount);
    case Block::Tiler:
      return g77 ? ArrayView<const CounterName>(kG77Tiler, kG77TilerCount) : ArrayView<const CounterName>(kG78Tiler, kG78TilerCount);
    case Block::MemorySystem:
      return g77 ? ArrayView<const CounterName>(kG77MemorySystem, kG77MemorySystemCount)
                 : ArrayView<const CounterName>(kG78MemorySystem, kG78MemorySystemCount);
    case Block::ShaderCore:
      return g77 ? ArrayView<const CounterName>(kG77ShaderCore, kG77ShaderCoreCount)
                 : ArrayView<const CounterName>(kG78ShaderCore, kG78ShaderCoreCount);
  }
  return {};
}

Optional<uint32_t> find(CounterLayout layout, Block block, StringView name) {
  for (const CounterName& counter : names(layout, block)) {
    if (name == StringView(counter.name)) {
      return uint32_t{counter.index};
    }
  }
  return {};
}

const char* name_at(CounterLayout layout, Block block, uint32_t index) {
  for (const CounterName& counter : names(layout, block)) {
    if (counter.index == index) {
      return counter.name;
    }
  }
  return nullptr;
}

Optional<uint64_t> block_offset(const SampleShape& shape, Block block, uint32_t instance) {
  uint64_t slot = 0;
  switch (block) {
    case Block::FrontEnd:
    case Block::Tiler:
      if (instance != 0) [[unlikely]] {
        return {};
      }
      slot = block == Block::FrontEnd ? 0 : 1;
      break;
    case Block::MemorySystem:
      if (instance >= shape.l2_slices) [[unlikely]] {
        return {};
      }
      slot = 2 + uint64_t{instance};
      break;
    case Block::ShaderCore:
      if (instance >= shape.core_id_range) [[unlikely]] {
        return {};
      }
      slot = 2 + uint64_t{shape.l2_slices} + instance;
      break;
    default:
      return {};
  }
  return slot * kBlockBytes;
}

Optional<uint32_t> read(ConstByteView sample, const SampleShape& shape, Block block, uint32_t instance, uint32_t index) {
  if (index >= kCountersPerBlock || sample.size() < shape.bytes()) [[unlikely]] {
    return {};
  }
  const Optional<uint64_t> base = block_offset(shape, block, instance);
  if (!base) [[unlikely]] {
    return {};
  }
  return pack::get_u32(sample, *base + 4u * index);
}

Optional<uint64_t> total(ConstByteView sample, const SampleShape& shape, CounterLayout layout, Block block, StringView name, uint64_t shader_present) {
  const Optional<uint32_t> index = find(layout, block, name);
  if (!index || sample.size() < shape.bytes()) [[unlikely]] {
    return {};
  }
  uint32_t instances = 1;
  if (block == Block::MemorySystem) {
    instances = shape.l2_slices;
  } else if (block == Block::ShaderCore) {
    instances = shape.core_id_range;
  }
  uint64_t sum = 0;
  for (uint32_t i = 0; i < instances; ++i) {
    if (block == Block::ShaderCore && (i >= 64 || ((shader_present >> i) & 1u) == 0)) {
      continue;   // a hole: an absent core's block is in the buffer but counts nothing
    }
    const Optional<uint32_t> value = read(sample, shape, block, i, *index);
    if (!value) [[unlikely]] {
      return {};
    }
    sum += *value;
  }
  return sum;
}

}  // namespace hardware::mali_valhall_jm::counters
