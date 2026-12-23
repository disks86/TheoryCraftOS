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

// The performance counters of a Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md section 15 "Performance counters" and MaliBifrost.Counters.md): the
// layout of a dump buffer, a bounds-checked reader of a dump, and the register sequences of a counter session (enable, sample, disable, and the
// re-enable after a GPU reset). The device (MaliBifrostDevice) owns one session and runs these under its lock.
//
//   const CounterLayout layout = counter_layout(properties);          // (L2 slices + fls(SHADER_PRESENT) + 2) blocks of 256 bytes
//   CounterDump dump(bytes, layout, counter_chip(properties.id.model->product));
//   Optional<uint32_t> active = dump.value_named(counters::Block::FrontEnd, 0, "GPU_ACTIVE");
//   Optional<uint32_t> mask = dump.enable_mask(counters::Block::ShaderCore, 2);   // header value 2 of core 2's block
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostCounterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostProperties.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_bifrost {

namespace perfcnt {
inline constexpr uint32_t kValuesPerBlock = 64;
inline constexpr uint32_t kBlockBytes = kValuesPerBlock * 4;
inline constexpr uint32_t kHeaderValues = 4;             // values 0 to 3 of a block: the header
inline constexpr uint32_t kHeaderEnableMask = 2;         // the PRFCNT_*_EN mask the block was sampled with
inline constexpr uint32_t kCounterSets = 2;              // sets 0 and 1 exist on Bifrost (SETSEL)
inline constexpr uint32_t kEnableAll = 0xFFFFFFFFu;      // Linux writes all ones
inline constexpr uint32_t kIrqSample = reg::kGpuIrqPerfcntSampleCompleted;                           // 0x10000
inline constexpr uint32_t kIrqSampleAndClean = reg::kGpuIrqPerfcntSampleCompleted | reg::kGpuIrqCleanCachesCompleted;   // 0x30000
inline constexpr uint64_t kSampleTimeoutUs = 1'000'000;  // Linux waits at most 1 s
inline constexpr uint64_t kSampleIntervalUs = 10;
// PERFCNT_DUMP state flags (section 17).
inline constexpr uint32_t kStateDead = 1u << 0;          // the session could not be re-enabled after a reset: disable it
inline constexpr uint32_t kStateInterrupted = 1u << 1;   // a GPU reset since the last dump lost the counters: retry
}  // namespace perfcnt

// The counter layout a product uses (MaliBifrost.Counters.md: the G52 r1 variant uses the G52 layout).
counters::Chip counter_chip(Product product);
const counters::ChipCounters& chip_counters(counters::Chip chip);

// Where each block sits in a dump buffer: front-end, tiler, one memory-system block per L2 slice, one shader-core block per bit position of
// SHADER_PRESENT up to its highest set bit (an absent core still takes a block).
struct CounterLayout {
  uint32_t l2_slices = 0;       // MEM_FEATURES[11:8] + 1
  uint32_t shader_blocks = 0;   // fls(SHADER_PRESENT)
  uint64_t shader_present = 0;
  uint32_t blocks() const { return 2 + l2_slices + shader_blocks; }
  uint64_t bytes() const { return uint64_t{blocks()} * perfcnt::kBlockBytes; }
  // The block number of `instance` of a block type; empty for an instance the GPU does not have (the front-end and tiler have instance 0 only).
  [[nodiscard]] Optional<uint32_t> block_index(counters::Block block, uint32_t instance) const;
  bool core_present(uint32_t core) const { return core < 64 && ((shader_present >> core) & 1) != 0; }
};
[[nodiscard]] CounterLayout counter_layout(const Properties& properties);
[[nodiscard]] CounterLayout counter_layout(uint32_t mem_features, uint64_t shader_present);

// A dump, read through bounds checks: every accessor is empty for a block, value or name outside the layout or the data.
class CounterDump {
 public:
  CounterDump(ConstByteView data, const CounterLayout& layout, counters::Chip chip) : data_(data), layout_(layout), chip_(chip) {}
  // The data holds the whole layout.
  bool complete() const { return data_.size() >= layout_.bytes(); }
  [[nodiscard]] Optional<uint32_t> value(counters::Block block, uint32_t instance, uint32_t index) const;
  [[nodiscard]] Optional<uint32_t> enable_mask(counters::Block block, uint32_t instance) const {
    return value(block, instance, perfcnt::kHeaderEnableMask);
  }
  // The index of a named counter of this chip's block type.
  [[nodiscard]] Optional<uint32_t> index_of(counters::Block block, StringView name) const;
  [[nodiscard]] Optional<uint32_t> value_named(counters::Block block, uint32_t instance, StringView name) const;
  // The sum of a named counter over every instance of its block type (absent cores' blocks included, as they are laid out).
  [[nodiscard]] Optional<uint64_t> total_named(counters::Block block, StringView name) const;

 private:
  ConstByteView data_;
  CounterLayout layout_;
  counters::Chip chip_;
};

// --- The register sequences (section 15 steps 1, 2, 4 and 5). The caller holds the device's lock, the GPU is powered, and the address space `as` holds
// the dump buffer at `base` (bound, with a reference the caller keeps for the session).

struct CounterEnables {
  uint32_t jm = perfcnt::kEnableAll, shader = perfcnt::kEnableAll, mmu_l2 = perfcnt::kEnableAll, tiler = perfcnt::kEnableAll;
};

// Step 1 before the address space is bound: GPU_INT_CLEAR = PERFCNT_SAMPLE_COMPLETED, GPU_CMD = PERFCNT_CLEAR.
void counters_clear(driver::IRegisterSpace& registers);
// Step 1 after the address space is bound and the cycle counter started: the four enables in Linux's order (JM, shader, MMU/L2, tiler), then
// PERFCNT_CFG = as << 4 | set << 8 | MANUAL.
void counters_program(driver::IRegisterSpace& registers, uint32_t as, uint32_t counter_set, const CounterEnables& enables);
// PERFCNT_CFG's value for a session.
constexpr uint32_t counters_config(uint32_t as, uint32_t counter_set, uint32_t mode) {
  return (mode & 0xF) | (as & 0xF) << 4 | (counter_set & 3) << 8;
}

enum class SampleResult : uint8_t { Done, SampleTimedOut, CleanTimedOut };
const char* sample_result_name(SampleResult result);
// Step 2: PERFCNT_BASE = `base`; GPU_INT_CLEAR = 0x30000; GPU_CMD = PERFCNT_SAMPLE; wait up to 1 s for PERFCNT_SAMPLE_COMPLETED; without ACE coherency
// (`coherency` ACE-Lite or none) then GPU_CMD = CLEAN_CACHES and wait for CLEAN_CACHES_COMPLETED.
[[nodiscard]] SampleResult counters_sample(MaliBifrostGpuControl& gpu, uint64_t base, uint32_t coherency);
// Step 4 (register part): PERFCNT_CFG = OFF, then the four enables = 0.
void counters_off(driver::IRegisterSpace& registers);

}  // namespace hardware::mali_bifrost
