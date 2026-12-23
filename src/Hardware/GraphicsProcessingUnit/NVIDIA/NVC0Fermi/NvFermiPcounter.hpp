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

// The Fermi performance counters, PCOUNTER (docs/Hardware/Nvidia/NVC0Fermi.md section 13.5): the counter domains of the GPCs, the
// memory partitions and the hub (0x180000-0x1b3fff, one 0x200-byte register block per domain), their trigger conditions (four 8-bit
// signal numbers and a 16-bit truth table each), the control word, the source filter, the user trigger, the signal status bits and the
// counters.
//
// The record (trace) modes 3 and 5 are refused: 13.5 lists the record block's registers (0x1b4000) without saying in which units the
// buffer start, limit and position are given. The domain-set control blocks (0x1b8000, 0x1bc000, 0x1be000) have no fields in the
// document and are not touched. Not synchronized: one owner programs a domain at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

namespace reg {
inline constexpr uint32_t kPcounterGpcBase = 0x180000;        // + gpc * 0x1000 + domain * 0x200
inline constexpr uint32_t kPcounterPartitionBase = 0x1a0000;  // + partition * 0x1000 + domain * 0x200
inline constexpr uint32_t kPcounterHubBase = 0x1b0000;        // + domain * 0x200
inline constexpr uint32_t kPcounterRecordBlock = 0x1b4000;
inline constexpr uint32_t kPcounterUnitStride = 0x1000;
inline constexpr uint32_t kPcounterDomainStride = 0x200;
// Offsets inside a domain block.
inline constexpr uint32_t kPcounterSignalStatus = 0x00;       // 0x00-0x1c: eight words, one bit per signal
inline constexpr uint32_t kPcounterPreSources = 0x40, kPcounterPreFunction = 0x44;
inline constexpr uint32_t kPcounterStartSources = 0x48, kPcounterStartFunction = 0x4c;
inline constexpr uint32_t kPcounterEventSources = 0x50, kPcounterEventFunction = 0x54;
inline constexpr uint32_t kPcounterStopSources = 0x58, kPcounterStopFunction = 0x5c;
inline constexpr uint32_t kPcounterSetFlag = 0x60, kPcounterClearFlag = 0x64;
inline constexpr uint32_t kPcounterCycles = 0x70, kPcounterEvent = 0x80, kPcounterStart = 0x88, kPcounterPre = 0x8c, kPcounterStop = 0x90;
inline constexpr uint32_t kPcounterThreshold = 0x98;
inline constexpr uint32_t kPcounterControl = 0x9c;            // bits 2:0 mode, 5:3 counter mode, 23:21 sampling period
inline constexpr uint32_t kPcounterState = 0xe4;
inline constexpr uint32_t kPcounterUserTrigger = 0xec;        // bits 3:0 levels, 7:4 pulses
inline constexpr uint32_t kPcounterFilter = 0x100;            // bits 30:0 source mask, bit 31 enable
}  // namespace reg

enum class NvFermiPcounterBlock : uint8_t { Gpc, Partition, Hub };

// Domains per GPC and per partition (13.5: 8 per GPC; a partition's 0x1000 bytes hold 8 blocks too). The hub's domains fill
// 0x1b0000-0x1b3fff, below the record block: 32 at most.
inline constexpr uint32_t kNvfPcounterDomainsPerUnit = 8;
inline constexpr uint32_t kNvfPcounterHubDomains = 32;
inline constexpr uint32_t kNvfPcounterSignals = 256;          // eight 32-bit status words

// The base of one counter domain. BadArgument for a GPC or memory partition (memory controller) the die does not have (table 1.5), a hub unit other than 0, or a
// domain beyond the block.
[[nodiscard]] NvFermiStatus nvf_pcounter_domain_base(const NvFermiChip& chip, NvFermiPcounterBlock block, uint32_t unit, uint32_t domain,
                                                     uint32_t* base);

// One trigger condition: the four signals it looks at and the truth table over them (bit i of `function` = the result for the input
// combination i, signal 0 the lowest bit of i).
struct NvFermiPcounterCondition {
  uint8_t signals[4] = {};
  uint16_t function = 0;
};
constexpr uint32_t nvf_pcounter_sources(const NvFermiPcounterCondition& c) {
  return uint32_t{c.signals[0]} | uint32_t{c.signals[1]} << 8 | uint32_t{c.signals[2]} << 16 | uint32_t{c.signals[3]} << 24;
}

enum class NvFermiPcounterMode : uint8_t { Halted = 0, Single = 1, Quad = 2, Record3 = 3, Record5 = 5 };

struct NvFermiPcounterConfig {
  NvFermiPcounterCondition pre, start, event, stop;
  uint32_t set_flag = 0;          // 0x60 and 0x64 as given: 13.5 names the conditions without a field layout
  uint32_t clear_flag = 0;
  uint32_t threshold = 0;
  bool filter = false;            // FILTER bit 31
  uint32_t filter_sources = 0;    // FILTER bits 30:0
  NvFermiPcounterMode mode = NvFermiPcounterMode::Single;
  uint8_t counter_mode = 0;       // CTRL bits 5:3
  uint8_t sampling_period = 0;    // CTRL bits 23:21: 0 off, 1-7 = 1K to 64K cycles
};
// The CTRL word of a configuration.
constexpr uint32_t nvf_pcounter_control(const NvFermiPcounterConfig& c) {
  return (uint32_t{static_cast<uint8_t>(c.mode)} & 7u) | (uint32_t{c.counter_mode} & 7u) << 3 | (uint32_t{c.sampling_period} & 7u) << 21;
}

// Programs a domain: CTRL halted first, then the four conditions (sources, function), the flag words, the threshold and the filter, and
// CTRL with the mode last. BadArgument for a counter mode or period above 7, filter sources in bit 31, a base that is not a domain base,
// or mode Halted (use nvf_pcounter_halt); Unsupported for the record modes (see the file comment). Nothing is written on a refusal.
[[nodiscard]] NvFermiStatus nvf_pcounter_configure(driver::IRegisterSpace& bar0, uint32_t base, const NvFermiPcounterConfig& config);
// CTRL bits 2:0 = 0 (halted), the other CTRL bits kept. BadArgument for a base that is not a domain base.
[[nodiscard]] NvFermiStatus nvf_pcounter_halt(driver::IRegisterSpace& bar0, uint32_t base);

struct NvFermiPcounterSample {
  uint32_t cycles = 0, event = 0, start = 0, pre = 0, stop = 0;
  uint32_t state = 0;             // STATE 0xe4, as read
};
// Reads the counters and STATE. NoDevice when every word reads all-ones; BadArgument for a base that is not a domain base.
[[nodiscard]] NvFermiStatus nvf_pcounter_read(driver::IRegisterSpace& bar0, uint32_t base, NvFermiPcounterSample* out);

// Whether `signal` (0-255) is asserted now (status word signal / 32, bit signal % 32). BadArgument for a base that is not a domain base.
[[nodiscard]] NvFermiStatus nvf_pcounter_signal(driver::IRegisterSpace& bar0, uint32_t base, uint8_t signal, bool* asserted);

// USER_TRIGGER: `levels` to bits 3:0, `pulses` to bits 7:4. BadArgument for a value above 4 bits or a base that is not a domain base.
[[nodiscard]] NvFermiStatus nvf_pcounter_user_trigger(driver::IRegisterSpace& bar0, uint32_t base, uint8_t levels, uint8_t pulses);

}  // namespace hardware::nv_fermi
