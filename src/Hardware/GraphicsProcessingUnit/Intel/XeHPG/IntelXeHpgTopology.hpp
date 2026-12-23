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

// What a GT of this family has (docs/Hardware/Intel/XeHPG.md 6.3, 7.4, 7.5): the fuse registers turned into the engine list, the DSS,
// EU and L3-bank masks, the compute engines that can exist, the MCR replication types of 6.3 with the steering target of each, and the
// command-streamer reference clock.
//
// Everything here is a pure function of register values, so that the bring-up reads the fuses once (read_fuses) and every later step uses
// the decoded XeHpgTopology. The steering targets are what IntelMemMcr is configured with (steer_topology) and what a batch-buffer read
// of an MCR register is steered to (CS_MMIO_GROUP_INSTANCE_SELECT, 6.3 and 10.2).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

// The raw fuse registers of one GT (7.5). On the media GT of Meteor Lake only `vebox_vdbox` exists (0x389140); the others stay 0.
struct FuseRegisters {
  uint32_t vebox_vdbox = 0;    // 0x9140: on this family the bits are enables, 7:0 VCS0-7, 19:16 VECS0-3
  uint32_t geometry_dss = 0;   // 0x913c
  uint32_t compute_dss = 0;    // 0x9144
  uint32_t eu_enable = 0;      // 0x9134 bits 7:0: one bit per EU pair
  uint32_t mirror_fuse3 = 0;   // 0x9118 bits 3:0 MEML3_EN
  uint32_t fuse4 = 0;          // 0x9114 bits 6:4 the L3 exclusion field (Meteor Lake, Arrow Lake)
};

enum class GtKind : uint8_t { Primary, Media };

struct XeHpgTopology {
  GtKind gt = GtKind::Primary;
  intel_mem::EngineSet engines;   // render, copy, compute, video, video enhance, GSC of this GT
  uint32_t geometry_dss = 0;
  uint32_t compute_dss = 0;
  uint32_t dss_mask() const { return geometry_dss | compute_dss; }
  uint32_t dss_count = 0;         // popcount of dss_mask
  uint16_t eu_mask = 0;           // per DSS: each fuse bit doubled (7.5 step 3)
  uint32_t eus_per_dss = 0;       // 2 * popcount(eu fuse)
  uint64_t l3_bank_mask = 0;      // 7.5 step 4
  uint32_t meml3 = 0;             // MEML3_EN (bits 3:0 of MIRROR_FUSE3)
  uint32_t l3_exclusion = 0;      // Meteor Lake: XEHP_FUSE4 bits 6:4
  uint32_t dss_per_group = 4;     // hwconfig key 70 / key 1, else 4 (6.3)
};

// 7.5: the engines and masks of one GT. `gsc_firmware`: GSCCS is listed only when the GSC firmware is loaded (step 6). Invalid when the
// primary GT has no DSS at all (every fuse zero: nothing could run) or a media GT has no media engine.
[[nodiscard]] XeHpgStatus decode_topology(const XeHpgIdentity& identity, GtKind gt, const FuseRegisters& fuses, bool gsc_firmware,
                                          XeHpgTopology* out);

// The fuse registers through the GT's uncore (forcewake as the companion's tables need). Dead if every register reads all-ones.
[[nodiscard]] XeHpgStatus read_fuses(intel_mem::IntelMemUncore& uncore, GtKind gt, FuseRegisters* out);

// 6.3 with the hwconfig table: DSS per steering group = key 70 (max subslices) / key 1 (max slices). Ignored when either is 0 or the
// division leaves a remainder (the table then does not describe groups this rule can use) or gives more than 32.
void set_dss_per_group(XeHpgTopology* topology, uint32_t max_subslices, uint32_t max_slices);

// --- 6.3: MCR replication types and steering targets.
enum class McrType : uint8_t {
  None,       // a plain register
  Implicit,   // DG2: steered by 0xfd0 / 0xfd8 / 0xfe0, never terminated: read plainly
  Instance0,  // Meteor Lake primary GT: always group 0, instance 0
  L3Bank,
  Mslice,
  Lncf,
  Dss,
  Oaddrm,     // Meteor Lake media GT
};
const char* mcr_type_name(McrType type);

// The type of a GT register offset (as the GT names it: on the media GT without the 0x380000 offset, except OADDRM which 6.3 gives with
// it). Where two DG2 ranges overlap (MSLICE 0xe900-0xffff and implicit 0xf000-0xffff) the implicit one wins: it is "never terminated".
McrType mcr_type(const XeHpgIdentity& identity, GtKind gt, uint32_t offset);

struct SteerTarget {
  uint32_t group = 0;
  uint32_t instance = 0;
};
// The live instance of a type (6.3, "computed once at initialization"). False for None and Implicit (no steering), and when the fuses name
// no live instance of the type (no DSS, no MEML3_EN bit).
[[nodiscard]] bool steer_target(const XeHpgIdentity& identity, const XeHpgTopology& topology, McrType type, SteerTarget* out);

// The ranges of 6.3 for a GT (inclusive; the media GT's with its 0x380000 as the document gives them). On DG2 the implicit ranges come
// first: they win where they overlap a replicated range.
struct McrRange {
  uint32_t first, last;
  McrType type;
};
ArrayView<const McrRange> mcr_ranges(const XeHpgIdentity& identity, GtKind gt);

// D5: IntelMemMcr's steering choices (its own tables, `read_target`) against 6.3 and the targets above, at the first, middle and last
// offset of every range of the GT. A replicated offset must be steered to this unit's target, an implicit or plain offset must not be
// steered. The result counts the differences and keeps the first ones; the bring-up logs it and reads such registers with read_mcr().
struct XeHpgSteeringMismatch {
  uint32_t offset = 0;             // GT-relative
  McrType type = McrType::None;
  bool expected_steered = false, got_steered = false;
  SteerTarget expected, got;
};
struct XeHpgSteeringCheck {
  static constexpr uint32_t kKept = 8;
  uint32_t checked = 0;
  uint32_t mismatches = 0;
  XeHpgSteeringMismatch kept[kKept];   // the first kKept differences
  uint32_t no_instance = 0;        // replicated offsets for which the fuses name no live instance (neither side can steer them)
};
[[nodiscard]] XeHpgStatus check_steering(const XeHpgIdentity& identity, GtKind gt, const XeHpgTopology& topology,
                                         const intel_mem::IntelMemMcr& mcr, XeHpgSteeringCheck* out);
// A read with this unit's choice (6.3): a plain read for a plain or implicitly steered offset, a steered read of the D3 target otherwise.
// The value is returned as read (all-ones is not judged here). NoWake when a forcewake well did not wake; Invalid when the fuses name no
// live instance of the offset's type; IntelMemMcr's own failures (a steering semaphore timeout) in this unit's terms.
[[nodiscard]] XeHpgStatus read_mcr(const XeHpgIdentity& identity, GtKind gt, const XeHpgTopology& topology, intel_mem::IntelMemUncore& uncore,
                                   intel_mem::IntelMemMcr& mcr, uint32_t offset, uint32_t* value);

// DG2 implicit steering defaults (6.3): slice 0, subslice 2 written to 0xfd0 and 0xfd8.
inline constexpr uint32_t kDg2ImplicitSteering = 0x02000000;

// The CS_MMIO_GROUP_INSTANCE_SELECT value (engine base + 0xcc) that steers a batch-buffer read (6.3): bit 30, group 29:23, instance 22:16.
constexpr uint32_t cs_steering_value(const SteerTarget& target) {
  return (1u << 30) | ((target.group & 0x7Fu) << 23) | ((target.instance & 0x7Fu) << 16);
}

// What IntelMemMcr is configured with for this GT.
intel_mem::SteerTopology steer_topology(const XeHpgTopology& topology, bool media_slice0_has_engine);

// --- 7.4: the reference clock.
// RPM_CONFIG0 (0xd00) bits 5:3 crystal (0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz, 3 = 25 MHz), bits 2:1 CTC shift. The command-streamer,
// context and OA timestamp frequency is crystal >> (3 - shift). Invalid for a crystal code above 3.
struct ReferenceClock {
  uint32_t crystal_hz = 0;
  uint32_t shift = 0;
  uint32_t timestamp_hz = 0;
  // Ticks to nanoseconds and back (64-bit intermediate; 0 for a clock not read yet).
  uint64_t ticks_to_ns(uint64_t ticks) const;
  uint64_t ns_to_ticks(uint64_t ns) const;
};
[[nodiscard]] XeHpgStatus decode_reference_clock(uint32_t rpm_config0, ReferenceClock* out);

}  // namespace hardware::intel_xehpg
