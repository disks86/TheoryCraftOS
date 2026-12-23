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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPcounter.hpp"

namespace hardware::nv_fermi {
namespace {

// Every 0x200-aligned address from the first GPC domain to the last hub domain is a domain base (the GPC and partition ranges are
// contiguous 0x1000-byte units of eight domains, the hub range ends at the record block).
bool domain_base(uint32_t base) {
  return base >= reg::kPcounterGpcBase && base < reg::kPcounterRecordBlock && (base & (reg::kPcounterDomainStride - 1)) == 0;
}

}  // namespace

NvFermiStatus nvf_pcounter_domain_base(const NvFermiChip& chip, NvFermiPcounterBlock block, uint32_t unit, uint32_t domain, uint32_t* base) {
  *base = 0;
  switch (block) {
    case NvFermiPcounterBlock::Gpc:
      if (unit >= chip.die.gpcs || domain >= kNvfPcounterDomainsPerUnit) [[unlikely]] return NvFermiStatus::BadArgument;
      *base = reg::kPcounterGpcBase + unit * reg::kPcounterUnitStride + domain * reg::kPcounterDomainStride;
      return NvFermiStatus::Ok;
    case NvFermiPcounterBlock::Partition:
      // A partition here is a memory controller (FBPA): GF108 has two behind its one ROP partition; elsewhere the counts are equal.
      if (unit >= chip.die.memory_controllers || domain >= kNvfPcounterDomainsPerUnit) [[unlikely]] return NvFermiStatus::BadArgument;
      *base = reg::kPcounterPartitionBase + unit * reg::kPcounterUnitStride + domain * reg::kPcounterDomainStride;
      return NvFermiStatus::Ok;
    case NvFermiPcounterBlock::Hub:
      if (unit != 0 || domain >= kNvfPcounterHubDomains) [[unlikely]] return NvFermiStatus::BadArgument;
      *base = reg::kPcounterHubBase + domain * reg::kPcounterDomainStride;
      return NvFermiStatus::Ok;
  }
  return NvFermiStatus::BadArgument;
}

NvFermiStatus nvf_pcounter_configure(driver::IRegisterSpace& bar0, uint32_t base, const NvFermiPcounterConfig& config) {
  if (!domain_base(base)) [[unlikely]] return NvFermiStatus::BadArgument;
  if (config.counter_mode > 7 || config.sampling_period > 7 || (config.filter_sources & 0x80000000u) != 0) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  if (config.mode == NvFermiPcounterMode::Record3 || config.mode == NvFermiPcounterMode::Record5) [[unlikely]] {
    return NvFermiStatus::Unsupported;
  }
  if (config.mode != NvFermiPcounterMode::Single && config.mode != NvFermiPcounterMode::Quad) [[unlikely]] return NvFermiStatus::BadArgument;

  bar0.update32(base + reg::kPcounterControl, 7u, 0);
  struct Pair {
    uint32_t sources, function;
    const NvFermiPcounterCondition& condition;
  };
  const Pair pairs[] = {{reg::kPcounterPreSources, reg::kPcounterPreFunction, config.pre},
                        {reg::kPcounterStartSources, reg::kPcounterStartFunction, config.start},
                        {reg::kPcounterEventSources, reg::kPcounterEventFunction, config.event},
                        {reg::kPcounterStopSources, reg::kPcounterStopFunction, config.stop}};
  for (const Pair& p : pairs) {
    bar0.write32(base + p.sources, nvf_pcounter_sources(p.condition));
    bar0.write32(base + p.function, p.condition.function);
  }
  bar0.write32(base + reg::kPcounterSetFlag, config.set_flag);
  bar0.write32(base + reg::kPcounterClearFlag, config.clear_flag);
  bar0.write32(base + reg::kPcounterThreshold, config.threshold);
  bar0.write32(base + reg::kPcounterFilter, (config.filter ? 0x80000000u : 0u) | config.filter_sources);
  bar0.write32(base + reg::kPcounterControl, nvf_pcounter_control(config));
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_pcounter_halt(driver::IRegisterSpace& bar0, uint32_t base) {
  if (!domain_base(base)) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0.update32(base + reg::kPcounterControl, 7u, 0);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_pcounter_read(driver::IRegisterSpace& bar0, uint32_t base, NvFermiPcounterSample* out) {
  *out = NvFermiPcounterSample{};
  if (!domain_base(base)) [[unlikely]] return NvFermiStatus::BadArgument;
  out->cycles = bar0.read32(base + reg::kPcounterCycles);
  out->event = bar0.read32(base + reg::kPcounterEvent);
  out->start = bar0.read32(base + reg::kPcounterStart);
  out->pre = bar0.read32(base + reg::kPcounterPre);
  out->stop = bar0.read32(base + reg::kPcounterStop);
  out->state = bar0.read32(base + reg::kPcounterState);
  const uint32_t all = out->cycles & out->event & out->start & out->pre & out->stop & out->state;
  if (all == 0xffffffffu) [[unlikely]] {
    *out = NvFermiPcounterSample{};
    return NvFermiStatus::NoDevice;
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_pcounter_signal(driver::IRegisterSpace& bar0, uint32_t base, uint8_t signal, bool* asserted) {
  *asserted = false;
  if (!domain_base(base)) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t word = bar0.read32(base + reg::kPcounterSignalStatus + (uint32_t{signal} / 32u) * 4u);
  *asserted = ((word >> (signal % 32u)) & 1u) != 0;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_pcounter_user_trigger(driver::IRegisterSpace& bar0, uint32_t base, uint8_t levels, uint8_t pulses) {
  if (!domain_base(base) || levels > 0xf || pulses > 0xf) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0.write32(base + reg::kPcounterUserTrigger, uint32_t{levels} | uint32_t{pulses} << 4);
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
