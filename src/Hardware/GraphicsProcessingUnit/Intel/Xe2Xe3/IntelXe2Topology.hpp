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

// What a GT of an Xe2/Xe3 device is made of (docs/Hardware/Intel/Xe2Xe3.md 7.3, 7.4, 6.3, 7.6): its reference clock, the Xe-core,
// EU and L3 bank masks and the engines its fuses allow, the instance every replicated unit's reads are steered to, and the compute
// slice assignment.
//
// The read functions only read registers: the caller holds the GT's forcewake well (7.4: "all of these are read with the GT forcewake
// domain held"). The computations are pure functions of the values read, so they are tested without a device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

// --- 7.3 clocks

struct Xe2Clock {
  bool valid = false;                 // a known crystal code; without it there is no reference clock and no idle-delay adjustment
  uint32_t crystal_hz = 0;            // 24 MHz, 19.2 MHz, 38.4 MHz, 25 MHz
  uint8_t shift = 0;                  // RPM_CONFIG0 bits 2:1
  uint32_t reference_hz = 0;          // crystal >> (3 - shift): the command-streamer timestamp frequency
  uint32_t timestamp_base_ps = 0;     // 83333 (24 MHz), 52083 (19.2 and 38.4 MHz), 80000 (25 MHz)
};
Xe2Clock decode_clock(uint32_t rpm_config0);
Xe2Clock read_clock(IntelXe2Mmio& mmio, Gt gt);

// Timestamp ticks to nanoseconds at the reference clock (rounded down; 0 without a valid clock).
uint64_t ticks_to_ns(const Xe2Clock& clock, uint64_t ticks);
// A `RING_IDLEDLY` value (units of 8 timestamp bases) to nanoseconds, and back (rounded up so the delay is never shorter).
uint64_t idle_delay_to_ns(const Xe2Clock& clock, uint32_t units);
uint32_t ns_to_idle_delay(const Xe2Clock& clock, uint64_t ns);

// --- 7.4 topology

inline constexpr uint32_t kMaxDssWords = 4;
inline constexpr uint32_t kL3BankWords = 16;   // 512 banks: 32 per node, 16 nodes (Xe3)

struct Xe2Fuses {   // the raw values read
  uint32_t geometry_dss[kMaxDssWords] = {};
  uint32_t compute_dss[kMaxDssWords] = {};
  uint32_t eu_enable = 0;
  uint32_t mirror_fuse3 = 0;
  uint32_t l3bank_enable = 0;
  uint32_t fuse4 = 0;                 // XEHP_FUSE4
  uint32_t service_copy_enable = 0;
  uint32_t vebox_vdbox = 0;           // media GT: GT_VEBOX_VDBOX_DISABLE
};

struct Xe2Topology {
  Gt gt = Gt::Primary;
  uint8_t dss_words = 0;              // 3, or 4 on 35.11; 0 on the media GT
  uint32_t geometry_dss[kMaxDssWords] = {};
  uint32_t compute_dss[kMaxDssWords] = {};
  uint8_t eu_mask = 0;                // one SIMD16 EU per bit, the same for every Xe-core
  uint16_t node_mask = 0;             // MIRROR_FUSE3 bits 31:16
  uint32_t l3_banks[kL3BankWords] = {};
  EngineMask engines = 0;
  bool mid_thread_preemption_fused_off = false;   // XEHP_FUSE4 bit 20 (primary GT, version 20+): use thread-group preemption

  bool has_dss(uint32_t n) const;
  uint32_t dss_count() const;         // Xe-cores in either mask
  uint32_t eu_per_dss() const { return static_cast<uint32_t>(__builtin_popcount(eu_mask)); }
  uint32_t l3_bank_count() const;
  // Lowest Xe-core present in either mask, lowest L3 bank; false when there is none.
  [[nodiscard]] bool lowest_dss(uint32_t* out) const;
  [[nodiscard]] bool lowest_l3_bank(uint32_t* out) const;
};

// 7.4. `gsc_firmware` says whether GSC firmware is available (without it gsccs0 is removed). The media GT gets only its engines: it
// has no Xe-cores, and its L3 fuses are not read (from version 30 it reports no L3 banks).
Xe2Topology compute_topology(Gt gt, uint16_t graphics_version, uint16_t media_version, const Xe2Fuses& fuses, bool gsc_firmware);
// Reads the fuses of one GT (the primary GT's Xe-core, EU, L3 and engine fuses; the media GT's engine fuse).
Xe2Fuses read_fuses(IntelXe2Mmio& mmio, Gt gt, uint16_t graphics_version);
// 7.4: when gsccs0 is removed, its interrupts are turned off: 0 to GUNIT_GSC_INTR_ENABLE, all-ones to GUNIT_GSC_INTR_MASK.
void disable_gsc_interrupts(IntelXe2Mmio& mmio);

// --- 6.3 steering targets

enum class SteerUnit : uint8_t { Dss, L3Bank, Node, SqidiPsmi, Gpmxmt, Instance0, Gam1, Count };
struct SteerTarget {
  uint8_t group = 0;
  uint8_t instance = 0;
};
struct Xe2SteerTargets {
  SteerTarget unit[static_cast<uint32_t>(SteerUnit::Count)] = {};
  uint32_t dss_per_group = 4;
  const SteerTarget& of(SteerUnit u) const { return unit[static_cast<uint32_t>(u)]; }
};
// The number of Xe-cores per steering group: ceil(max subslices / max slices) from the GuC hardware configuration (attributes 70 and
// 1); 4 when either is missing (0) .
uint32_t dss_per_group(uint32_t max_subslices, uint32_t max_slices);
// The targets of one GT (6.3 "How to pick the group and instance"). On the primary GT the GPMXMT entry is unused; on the media GT
// only GPMXMT and instance 0 apply.
Xe2SteerTargets compute_steer_targets(const Xe2Topology& topology, uint16_t media_version, uint32_t dss_per_group);

// The steering register value for a read (bit 31 set) and for a write to one instance (bit 31 clear) (6.3).
inline constexpr uint32_t kSteerMulticast = 1u << 31;
constexpr uint32_t steer_value(SteerTarget target, bool multicast) {
  return (multicast ? kSteerMulticast : 0u) | ((uint32_t{target.group} & 0x1Fu) << 8) | (uint32_t{target.instance} & 0xFu);
}
// `CS_MMIO_GROUP_INSTANCE_SELECT` (engine base + 0xCC): bit 30, group in 29:23, instance in 22:16 (6.3).
constexpr uint32_t cs_group_instance_select(SteerTarget target) {
  return (1u << 30) | ((uint32_t{target.group} & 0x7Fu) << 23) | ((uint32_t{target.instance} & 0x7Fu) << 16);
}

// --- 7.6 compute slice assignment

struct CcsModeResult {
  bool ok = false;                    // false: no compute engine, k is 0, larger than the engines, or does not divide the cslices
  uint32_t ccs_mode = 0xFFF;          // the CCS_MODE value
  uint32_t cslices = 0;               // one per fused compute engine
  EngineMask exposed = 0;             // the compute engines given to users: the first k
};
// `compute_engines`: the topology's engines (only ccs0 to ccs3 are looked at). `k`: how many compute engines share the cslices.
CcsModeResult compute_ccs_mode(EngineMask compute_engines, uint32_t k);
// Writes CCS_MODE and, before version 35, sets the fixed slice mode bit of RCU_MODE (masked). Call after every GT reset. Writes
// nothing and returns false for a result that is not ok.
[[nodiscard]] bool program_ccs_mode(IntelXe2Mmio& mmio, const CcsModeResult& mode, uint16_t graphics_version);

}  // namespace hardware::intel_xe2
