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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostCounters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_bifrost {

counters::Chip counter_chip(Product product) {
  // Indexed by Product (G71, G72, G51, G76, G52, G52R1, G31).
  static constexpr counters::Chip kChip[kProductCount] = {counters::Chip::G71, counters::Chip::G72, counters::Chip::G51, counters::Chip::G76,
                                                          counters::Chip::G52, counters::Chip::G52, counters::Chip::G31};
  const uint32_t index = static_cast<uint32_t>(product);
  return index < kProductCount ? kChip[index] : counters::Chip::G71;
}

const counters::ChipCounters& chip_counters(counters::Chip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return counters::kChips[index < counters::kChipCount ? index : 0];
}

CounterLayout counter_layout(uint32_t mem_features, uint64_t shader_present) {
  CounterLayout layout;
  layout.l2_slices = ((mem_features >> 8) & 0xF) + 1;
  layout.shader_present = shader_present;
  layout.shader_blocks = shader_present ? 64u - static_cast<uint32_t>(__builtin_clzll(shader_present)) : 0u;
  return layout;
}

CounterLayout counter_layout(const Properties& properties) {
  return counter_layout(properties.raw.mem_features, properties.raw.shader_present);
}

Optional<uint32_t> CounterLayout::block_index(counters::Block block, uint32_t instance) const {
  switch (block) {
    case counters::Block::FrontEnd: return instance == 0 ? Optional<uint32_t>(0u) : Optional<uint32_t>();
    case counters::Block::Tiler: return instance == 0 ? Optional<uint32_t>(1u) : Optional<uint32_t>();
    case counters::Block::MemorySystem: return instance < l2_slices ? Optional<uint32_t>(2 + instance) : Optional<uint32_t>();
    case counters::Block::ShaderCore: return instance < shader_blocks ? Optional<uint32_t>(2 + l2_slices + instance) : Optional<uint32_t>();
  }
  return Optional<uint32_t>();
}

Optional<uint32_t> CounterDump::value(counters::Block block, uint32_t instance, uint32_t index) const {
  if (index >= perfcnt::kValuesPerBlock) [[unlikely]] return Optional<uint32_t>();
  const Optional<uint32_t> number = layout_.block_index(block, instance);
  if (!number.has_value()) [[unlikely]] return Optional<uint32_t>();
  const uint64_t offset = uint64_t{*number} * perfcnt::kBlockBytes + uint64_t{index} * 4;
  ConstByteView bytes;
  if (!data_.try_subview(offset, 4, &bytes)) [[unlikely]] return Optional<uint32_t>();
  ByteReader reader(bytes);
  return reader.le32();
}

Optional<uint32_t> CounterDump::index_of(counters::Block block, StringView name) const {
  const uint32_t type = static_cast<uint32_t>(block);
  if (type >= counters::kBlockTypes) [[unlikely]] return Optional<uint32_t>();
  const counters::BlockCounters& table = chip_counters(chip_).blocks[type];
  for (const counters::CounterName& counter : ArrayView<const counters::CounterName>(table.counters, table.count))
    if (StringView(counter.name) == name) return uint32_t{counter.index};
  return Optional<uint32_t>();
}

Optional<uint32_t> CounterDump::value_named(counters::Block block, uint32_t instance, StringView name) const {
  const Optional<uint32_t> index = index_of(block, name);
  if (!index.has_value()) [[unlikely]] return Optional<uint32_t>();
  return value(block, instance, *index);
}

Optional<uint64_t> CounterDump::total_named(counters::Block block, StringView name) const {
  const Optional<uint32_t> index = index_of(block, name);
  if (!index.has_value()) [[unlikely]] return Optional<uint64_t>();
  uint64_t total = 0;
  for (uint32_t instance = 0;; ++instance) {
    if (!layout_.block_index(block, instance).has_value()) break;
    const Optional<uint32_t> v = value(block, instance, *index);
    if (!v.has_value()) [[unlikely]] return Optional<uint64_t>();
    total += *v;
  }
  return total;
}

void counters_clear(driver::IRegisterSpace& registers) {
  registers.write32(reg::kGpuIntClear, perfcnt::kIrqSample);
  registers.write32(reg::kGpuCmd, reg::kGpuCmdPerfcntClear);
}

void counters_program(driver::IRegisterSpace& registers, uint32_t as, uint32_t counter_set, const CounterEnables& enables) {
  registers.write32(reg::kPrfcntJmEn, enables.jm);
  registers.write32(reg::kPrfcntShaderEn, enables.shader);
  registers.write32(reg::kPrfcntMmuL2En, enables.mmu_l2);
  registers.write32(reg::kPrfcntTilerEn, enables.tiler);
  registers.write32(reg::kPerfcntCfg, counters_config(as, counter_set, reg::kPerfcntModeManual));
}

const char* sample_result_name(SampleResult result) {
  static constexpr const char* kNames[] = {"done", "the sample did not complete", "the cache clean did not complete"};
  const uint32_t index = static_cast<uint32_t>(result);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

SampleResult counters_sample(MaliBifrostGpuControl& gpu, uint64_t base, uint32_t coherency) {
  driver::IRegisterSpace& registers = gpu.registers();
  registers.write32(reg::kPerfcntBaseLo, static_cast<uint32_t>(base));
  registers.write32(reg::kPerfcntBaseHi, static_cast<uint32_t>(base >> 32));
  registers.write32(reg::kGpuIntClear, perfcnt::kIrqSampleAndClean);
  const uint32_t before = gpu.sample_completions();
  registers.write32(reg::kGpuCmd, reg::kGpuCmdPerfcntSample);
  if (!gpu.wait_for(perfcnt::kSampleTimeoutUs, perfcnt::kSampleIntervalUs, [&] { return gpu.sample_completions() != before; })) [[unlikely]]
    return SampleResult::SampleTimedOut;
  // With ACE the GPU's writes are already visible to the CPU; with ACE-Lite or none they may still sit in L2.
  if (coherency != reg::kCoherencyAce && !gpu.clean_caches(false)) [[unlikely]] return SampleResult::CleanTimedOut;
  return SampleResult::Done;
}

void counters_off(driver::IRegisterSpace& registers) {
  registers.write32(reg::kPerfcntCfg, counters_config(0, 0, reg::kPerfcntModeOff));
  registers.write32(reg::kPrfcntJmEn, 0);
  registers.write32(reg::kPrfcntShaderEn, 0);
  registers.write32(reg::kPrfcntMmuL2En, 0);
  registers.write32(reg::kPrfcntTilerEn, 0);
}

}  // namespace hardware::mali_bifrost
