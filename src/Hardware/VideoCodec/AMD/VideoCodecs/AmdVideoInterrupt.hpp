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

// Interrupts of the AMD video engines (docs/Hardware/AMD/VideoCodecs.md sections 4.3 and 14): the GPU family unit's interrupt handler
// hands each IH entry of a video client here and gets back the ring whose fences to process, a poisoned-read report (RAS), or nothing
// (an entry no ring of this engine raises). The route is the exact inverse of ring_interrupt() of the catalog, which each answer is
// checked against. VCE 3 is the one engine whose trap must be acknowledged on the engine (vce3_acknowledge_trap, at the start of the
// handler); every other engine needs no acknowledgement.
//
// Pure functions of their arguments (no state): safe from an interrupt handler on any core. vce3_acknowledge_trap writes one register.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_video {

// The fields of one IH entry the routing reads.
struct IhEntry {
  IhClient client = IhClient::Legacy;
  uint32_t source = 0;
  uint32_t src_data0 = 0;       // VCE 1-3: the ring; VCE 4: the context id; unused elsewhere
  uint32_t node_instance = 0;   // VCN 4.0.3 / 5.0.1 / 5.0.2: the VCN instance the family unit decoded from node_id / ring_id
};

enum class InterruptAction : uint8_t {
  Fence,    // process the fences of `ring_kind` ring `ring` of `instance`
  Poison,   // the engine read poisoned memory: report a RAS error and reset the engine (`poison` names the block)
  Ignore,   // a source the engine raises that no driver path uses (VCN 4.0/5.0 UVD trap, 114)
};
enum class PoisonBlock : uint8_t { None, Vcn, JpegDecode, JpegEncode };

struct InterruptRoute {
  InterruptAction action = InterruptAction::Ignore;
  RingKind ring_kind = RingKind::Decode;
  uint32_t instance = 0;
  uint32_t ring = 0;
  PoisonBlock poison = PoisonBlock::None;
};

// `engine` and `version` as for ring_interrupt (UVD or VCE version for those engines, the VCN version for VCN and its JPEG rings).
// Empty: no ring of this engine raises the entry (a wrong client, an unknown source, a ring or instance the version does not have).
Optional<InterruptRoute> route_interrupt(EngineKind engine, IpVersion version, const IhEntry& entry);

inline constexpr uint32_t kSourceVcnUvdTrap = 114;   // VCN 4.0 / 5.0: raised, not used

// VCE 3.x: VCE_SYS_INT_STATUS.VCE_SYS_INT_TRAP_INTERRUPT_INT = 1 (write one to clear), first thing in the handler. Unsupported for every
// other VCE version (VCE 1, 2 and 4 have no acknowledgement); RegisterFault when the register cannot be reached.
[[nodiscard]] EngineStatus vce3_acknowledge_trap(AmdVideoRegisters& regs, IpVersion vce);

}  // namespace hardware::amd_video
