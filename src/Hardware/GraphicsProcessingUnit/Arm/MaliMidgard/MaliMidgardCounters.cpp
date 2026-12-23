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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_midgard::counters {
namespace {

bool same_name(const char* table, const char* name, uint32_t length) {
  if (!table) return false;
  for (uint32_t i = 0; i < length; ++i) {
    if (table[i] == '\0' || table[i] != name[i]) return false;
  }
  return table[length] == '\0';
}

bool add(DumpLayout* out, CounterBlock type, bool reserved, uint32_t instance) {
  if (out->block_count >= kMaxDumpBlocks) [[unlikely]] return false;
  out->blocks[out->block_count++] = DumpBlock{type, reserved, static_cast<uint8_t>(instance)};
  return true;
}

uint32_t highest_bit_plus_one(uint64_t mask) { return mask == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(mask)); }

}  // namespace

uint32_t model_index(const Identity& identity) {
  if (!identity.product || !identity.product->model) [[unlikely]] return kModelCount;
  for (uint32_t i = 0; i < kModelCount; ++i) {
    const char* a = kModelNames[i];
    const char* b = identity.product->model;
    uint32_t n = 0;
    while (a[n] != '\0' && a[n] == b[n]) ++n;
    if (a[n] == '\0' && b[n] == '\0') return i;
  }
  return kModelCount;
}

const CounterInfo* find_counter(uint32_t model, CounterBlock block, uint32_t index) {
  for (const CounterInfo& info : kCounters) {
    if (info.model == model && info.block == block && info.index == index) return &info;
  }
  return nullptr;
}

const CounterInfo* find_counter_by_name(uint32_t model, CounterBlock block, const char* name, uint32_t length) {
  if (!name) [[unlikely]] return nullptr;
  for (const CounterInfo& info : kCounters) {
    if (info.model != model || info.block != block) continue;
    if (same_name(info.name, name, length) || same_name(info.mesa_name, name, length)) return &info;
  }
  return nullptr;
}

uint32_t DumpLayout::find(CounterBlock type, uint32_t instance) const {
  for (uint32_t i = 0; i < block_count; ++i) {
    if (blocks[i].type == type && blocks[i].instance == instance) return i;
  }
  return kMaxDumpBlocks;
}

bool build_dump_layout(const Identity& identity, const Features& features, DumpLayout* out) {
  if (!out) [[unlikely]] return false;
  *out = DumpLayout{};
  if (identity.v5()) {
    // Job manager, tiler, one memory block per L2 slice, one shader-core block per core position (absent cores reserved).
    if (!add(out, CounterBlock::kJobManager, false, 0) || !add(out, CounterBlock::kTiler, false, 0)) [[unlikely]] return false;
    for (uint32_t slice = 0; slice < features.l2_slices; ++slice) {
      if (!add(out, CounterBlock::kMemory, false, slice)) [[unlikely]] return false;
    }
    const uint32_t positions = highest_bit_plus_one(features.shader_present);
    for (uint32_t core = 0; core < positions; ++core) {
      if (!add(out, CounterBlock::kShaderCore, ((features.shader_present >> core) & 1) == 0, core)) [[unlikely]] return false;
    }
    return positions != 0;
  }
  if (!identity.v4()) [[unlikely]] return false;
  // Eight blocks per core group, group 0 first (kbase): four shader-core positions, tiler, memory, reserved, job manager (group 0 only).
  const uint32_t groups = features.core_groups;
  if (groups == 0) [[unlikely]] return false;
  for (uint32_t group = 0; group < groups; ++group) {
    const uint64_t cores = core_group_mask(features.shader_present, features.l2_present, group);
    uint32_t taken = 0;
    uint64_t rest = cores;
    for (uint32_t slot = 0; slot < 4; ++slot) {
      // The first to fourth core of the group: its position in SHADER_PRESENT; a missing one is reserved.
      const bool present = rest != 0;
      const uint32_t core = present ? static_cast<uint32_t>(__builtin_ctzll(rest)) : 0;
      if (present) rest &= rest - 1;
      if (!add(out, CounterBlock::kShaderCore, !present, present ? core : 0xFF)) [[unlikely]] return false;
      taken += present;
    }
    if (!add(out, CounterBlock::kTiler, false, group) || !add(out, CounterBlock::kMemory, false, group) ||
        !add(out, CounterBlock::kJobManager, true, 0xFF) || !add(out, CounterBlock::kJobManager, group != 0, group == 0 ? 0 : 0xFF)) [[unlikely]]
      return false;
    (void)taken;
  }
  return true;
}

bool read_counter(ConstByteView dump, const DumpLayout& layout, uint32_t block, uint32_t index, uint32_t* value) {
  if (!value || block >= layout.block_count || index < kHeaderCounters || index >= kCountersPerBlock) [[unlikely]] return false;
  if (dump.size() < layout.bytes()) [[unlikely]] return false;
  ConstByteView word;
  if (!dump.try_subview(uint64_t{block} * kBlockBytes + uint64_t{index} * 4, 4, &word)) [[unlikely]] return false;
  ByteReader reader(word);
  *value = reader.le32();
  return reader.ok();
}

bool read_enable_mask(ConstByteView dump, const DumpLayout& layout, uint32_t block, uint32_t* mask) {
  if (!mask || block >= layout.block_count || dump.size() < layout.bytes()) [[unlikely]] return false;
  ConstByteView word;
  if (!dump.try_subview(uint64_t{block} * kBlockBytes + kEnableMaskOffset, 4, &word)) [[unlikely]] return false;
  ByteReader reader(word);
  *mask = reader.le32();
  return reader.ok();
}

}  // namespace hardware::mali_midgard::counters

namespace hardware::mali_midgard {

const char* perf_status_name(PerfStatus status) {
  switch (status) {
    case PerfStatus::kOk: return "ok";
    case PerfStatus::kNotEnabled: return "performance counters not enabled";
    case PerfStatus::kBusy: return "a sample is in progress";
    case PerfStatus::kTimeout: return "the counter sample did not complete within 1 s";
    case PerfStatus::kBadAddress: return "bad dump address";
  }
  return "unknown";
}

void MaliMidgardPerfCounters::enable(const Identity& identity, uint32_t as, bool coherent_ace) {
  const bool tiler_late = identity.has(Issue::kI8186);
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqPrfcntSampleCompleted);
  registers_.write32(reg::kGpuCommand, reg::kGpuCommandPrfcntClear);
  registers_.write32(reg::kPrfcntJmEn, 0xFFFFFFFFu);
  registers_.write32(reg::kPrfcntShaderEn, 0xFFFFFFFFu);
  registers_.write32(reg::kPrfcntTilerEn, tiler_late ? 0u : 0xFFFFFFFFu);
  registers_.write32(reg::kPrfcntMmuL2En, 0xFFFFFFFFu);
  registers_.write32(reg::kPrfcntConfig, reg::kPrfcntConfig_As.place(as & 0xF) | reg::kPrfcntConfig_Mode.place(kModeManual));
  // Erratum 8186: the tiler counters are enabled only after PRFCNT_CONFIG.
  if (tiler_late) registers_.write32(reg::kPrfcntTilerEn, 0xFFFFFFFFu);
  as_ = as & 0xF;
  coherent_ace_ = coherent_ace;
  enabled_ = true;
  interrupted_ = false;
  state_ = State::kIdle;
}

void MaliMidgardPerfCounters::disable() {
  registers_.write32(reg::kPrfcntConfig, 0);
  registers_.write32(reg::kPrfcntJmEn, 0);
  registers_.write32(reg::kPrfcntShaderEn, 0);
  registers_.write32(reg::kPrfcntTilerEn, 0);
  registers_.write32(reg::kPrfcntMmuL2En, 0);
  enabled_ = false;
  state_ = State::kIdle;
}

void MaliMidgardPerfCounters::advance(uint32_t status) {
  if (state_ == State::kSampling && (status & reg::kGpuIrqPrfcntSampleCompleted) != 0) {
    // 14.4 step 3: the dump is in the L2; clean it out to memory unless the coherency is full ACE.
    if (coherent_ace_) {
      state_ = State::kDone;
      return;
    }
    state_ = State::kCleaning;
    registers_.write32(reg::kGpuCommand, reg::kGpuCommandCleanCaches);
    return;
  }
  if (state_ == State::kCleaning && (status & reg::kGpuIrqCleanCachesCompleted) != 0) state_ = State::kDone;
}

bool MaliMidgardPerfCounters::handle_gpu_interrupt(uint32_t status) {
  if (state_ != State::kSampling && state_ != State::kCleaning) return false;
  const uint32_t bits = status & (reg::kGpuIrqPrfcntSampleCompleted | reg::kGpuIrqCleanCachesCompleted);
  if (bits == 0) return false;
  advance(bits);
  return true;
}

PerfStatus MaliMidgardPerfCounters::sample(uint64_t dump_gpu_va, Pump pump, void* pump_context) {
  if (!enabled_) [[unlikely]] return PerfStatus::kNotEnabled;
  if (state_ == State::kSampling || state_ == State::kCleaning) [[unlikely]] return PerfStatus::kBusy;
  if (dump_gpu_va == 0 || (dump_gpu_va & 0xFFF) != 0) [[unlikely]] return PerfStatus::kBadAddress;
  registers_.write64_split(reg::kPrfcntBaseLo, dump_gpu_va);
  registers_.write32(reg::kGpuIrqClear, reg::kGpuIrqPrfcntSampleCompleted | reg::kGpuIrqCleanCachesCompleted);
  state_ = State::kSampling;
  registers_.write32(reg::kGpuCommand, reg::kGpuCommandPrfcntSample);
  const uint64_t start = time_.now_us();
  for (;;) {
    if (pump) pump(pump_context);
    if (state_ == State::kDone) break;
    // Without the interrupt (or before the bottom half ran): look at RAWSTAT, take the bit, and clear it as the bottom half would (14.4 step 5).
    const uint32_t raw = registers_.read32(reg::kGpuIrqRawstat);
    const uint32_t wanted = state_ == State::kSampling ? reg::kGpuIrqPrfcntSampleCompleted : reg::kGpuIrqCleanCachesCompleted;
    if ((raw & wanted) != 0) {
      registers_.write32(reg::kGpuIrqClear, wanted);
      advance(wanted);
      continue;
    }
    if (time_.now_us() - start >= kSampleLimitUs) [[unlikely]] {
      state_ = State::kIdle;
      return PerfStatus::kTimeout;
    }
    time_.delay_us(kSampleStepUs);
  }
  state_ = State::kIdle;
  return PerfStatus::kOk;
}

}  // namespace hardware::mali_midgard
