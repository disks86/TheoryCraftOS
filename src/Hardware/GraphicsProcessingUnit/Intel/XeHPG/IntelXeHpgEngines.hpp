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

// The engines of a GT (docs/Hardware/Intel/XeHPG.md 5.2, 6.2, 7.5, 7.6, 7.7, 10.6): their MMIO bases and forcewake wells, the
// forcewake configuration of each GT from the fused engines, the engine defaults every engine gets, and the compute-slice assignment
// (RCU_MODE and CCS_MODE).
//
// The engine list is built from the decoded fuses (XeHpgTopology) and the CCS mode plan, which decides how many compute engines are
// exposed: i915 and xe expose one by default on DG2 (10.6), and Wa_14019159160 / Wa_16019325821 make the fixed slice mode mandatory there.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

class WaRegisterList;

struct XeHpgEngine {
  intel_mem::EngineClass engine_class = intel_mem::EngineClass::Render;
  uint8_t instance = 0;
  GtKind gt = GtKind::Primary;
  intel_mem::Domain domain = intel_mem::Domain::Render;   // the forcewake well behind the engine (6.2)
  uint32_t base = 0;                                      // MMIO base (5.2)
  const char* name = "";
};

// 5.2: the MMIO base of an engine. False for an engine this family does not have (OTHER class instances other than the GSC, CCS4...).
[[nodiscard]] bool engine_base(intel_mem::EngineClass engine_class, uint32_t instance, uint32_t* base);
// 6.2: its forcewake well: RCS and CCS RENDER, BCS GT, VCSn VDBOXn, VECSn VEBOXn, GSCCS GSC.
[[nodiscard]] bool engine_domain(intel_mem::EngineClass engine_class, uint32_t instance, intel_mem::Domain* domain);

inline constexpr uint32_t kMaxEngines = 19;   // RCS0, BCS0, CCS0-3, VCS0-7, VECS0-3, GSCCS0
inline constexpr uint32_t kGscInstance = 0;   // GSCCS0 is class OTHER, instance 0 as an engine of the media GT

struct XeHpgEngineList {
  XeHpgEngine engines[kMaxEngines];
  uint32_t count = 0;
  ArrayView<const XeHpgEngine> view() const { return ArrayView<const XeHpgEngine>(engines, count); }
  const XeHpgEngine* find(intel_mem::EngineClass engine_class, uint32_t instance) const;
  // The engine on which "first render or compute" workarounds and RCU_MODE go: RCS0 if the GT has it, else the lowest CCS. Null on a GT
  // with neither (the media GT).
  const XeHpgEngine* first_render_compute() const;
};

// --- 10.6: compute slices and CCS mode.
struct CcsModePlan {
  bool fixed = false;             // fixed slice mode (DG2: Wa_14019159160, Wa_16019325821)
  uint32_t rcu_mode = 0;          // the masked RCU_MODE write: CCS enable, with fixed slice mode on DG2
  uint32_t ccs_mode = 0;          // CCS_MODE (only written in fixed mode): 3 bits per compute slice, 7 = unassigned
  uint16_t exposed = 0;           // CCS instances exposed (bit n: CCSn)
  uint8_t slices = 0;             // compute slices present (bit n: quadrant n of the DSS mask has a DSS)
};
// `engines_wanted` compute engines are exposed (1 is the default of both Linux drivers; xe allows 1, 2 or 4). BadArgument when the GT
// has fewer CCS engines, when the count does not divide the number of compute slices, or for 0; Unsupported on the media GT.
[[nodiscard]] XeHpgStatus plan_ccs_mode(const XeHpgIdentity& identity, const XeHpgTopology& topology, uint32_t engines_wanted, CcsModePlan* out);
// The RCU_MODE entry (and in fixed mode the CCS_MODE entry) on the engine list of the first render or compute engine (7.7: so that they
// survive engine resets and the GuC restores them).
[[nodiscard]] XeHpgStatus add_ccs_mode(const CcsModePlan& plan, WaRegisterList* engine_list);

// The engines of a GT: every fused-in engine (7.5), with the compute engines cut to those the plan exposes (`plan` null: all of them).
[[nodiscard]] XeHpgStatus list_engines(const XeHpgTopology& topology, const CcsModePlan* plan, XeHpgEngineList* out);

// --- 6.2: forcewake of each GT.
// The IntelMemForcewake configuration of a GT: the device, the media GT flag, and the video wells that exist after the fuses (7.5).
intel_mem::IntelMemForcewake::Config forcewake_config(const XeHpgIdentity& identity, const XeHpgTopology& topology);
// The wells a GT of this family has (6.2): GT and RENDER on the primary GT (with the VDBOX / VEBOX wells of the fused-in video engines on
// DG2), and GT, VDBOX0, VDBOX2, VEBOX0, GSC on the media GT of Meteor Lake (those that are fused in).
intel_mem::DomainMask expected_domains(const XeHpgIdentity& identity, const XeHpgTopology& topology);
// The request and acknowledge registers 6.2 gives for a well (offsets from BAR 0, the media GT's 0x380000 included).
[[nodiscard]] bool documented_forcewake_registers(const XeHpgIdentity& identity, GtKind gt, intel_mem::Domain domain,
                                                  intel_mem::ForcewakeRegisters* out);
// Checks the memory-and-submission unit's forcewake against 6.2 (bring-up step 7): every well 6.2 names exists with its documented
// registers and no other well exists. Invalid (with the first differing well in `*bad`) otherwise.
[[nodiscard]] XeHpgStatus check_forcewake(const XeHpgIdentity& identity, const XeHpgTopology& topology,
                                          const intel_mem::IntelMemForcewake& forcewake, intel_mem::Domain* bad);

// --- 7.6: engine defaults.
inline constexpr uint32_t kGsccsIdleWaitTime = 0xa;
// The RING_CMD_CCTL value: both override fields (13:8 write, 6:1 read) set to the uncached MOCS index, as a masked write.
uint32_t cmd_cctl_value(uint32_t uncached_mocs);
// Steps 1 to 4 and 6 of 7.6 for one engine, with its forcewake well held: RING_HWSTAM, RING_HWS_PGA (read back), GFX_MODE (legacy mode
// off), RING_CMD_CCTL, and on the GSC engine RING_PSMI_CTL bit 0 cleared and the idle wait time. `status_page` is the GGTT address of the
// engine's 4 KiB status page: BadArgument when it is not 4 KiB aligned or not below 4 GiB. NoWake when the well does not wake, Dead when
// HWS_PGA reads all-ones, Invalid when it does not read back.
[[nodiscard]] XeHpgStatus program_engine_defaults(const XeHpgIdentity& identity, const XeHpgEngine& engine, uint64_t status_page,
                                                  intel_mem::IntelMemUncore& uncore);
// Step 5: BLIT_CCTL of a copy engine with the uncached MOCS index, as a context-list entry (the register is part of the context image).
// Nothing for other classes.
[[nodiscard]] XeHpgStatus add_engine_context_defaults(const XeHpgIdentity& identity, const XeHpgEngine& engine, WaRegisterList* context_list);

}  // namespace hardware::intel_xehpg
