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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGmc.hpp"

namespace hardware::amd_navi2x {
namespace {

const HubRegs& mmhub_table(const Navi2xIdentity& id) {
  const HubRegs* regs = mmhub_regs(id.mmhub_sequences);
  return regs ? *regs : mmhub21_regs();   // never used: supported() is false then
}

}  // namespace

const char* gmc_step_name(GmcStep step) {
  switch (step) {
    case GmcStep::kNone: return "none";
    case GmcStep::kUtcl2Harvest: return "UTCL2 harvest";
    case GmcStep::kGfxhub: return "GFXHUB enable";
    case GmcStep::kMmhub: return "MMHUB enable";
    case GmcStep::kFaultDefaults: return "fault defaults";
    case GmcStep::kMmhubFlush: return "MMHUB VMID 0 flush";
    case GmcStep::kGfxhubFlush: return "GFXHUB VMID 0 flush";
  }
  return "unknown";
}

AmdNavi2xGmc::AmdNavi2xGmc(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id)
    : id_(id),
      supported_(mmhub_regs(id.mmhub_sequences) != nullptr && id.hdp_sequences != HdpSequences::kUnknown && id.info != nullptr),
      gc_bases_{id.gc_bases.segment[0], id.gc_bases.segment[1], id.gc_bases.segment[2]},
      gfxhub_(mmio, gfxhub21_regs(), gc_bases_),
      mmhub_(mmio, mmhub_table(id), id.mmhub_bases),
      hdp_(mmio, id.hdp_sequences, id.hdp_base) {}

HubStatus AmdNavi2xGmc::enable(const GmcConfig& c, GmcStep* failed) {
  *failed = GmcStep::kNone;
  if (!supported_) [[unlikely]] return HubStatus::kNotSupported;
  const bool vf = c.hub.virtual_function;
  const bool gfx = !c.s0ix_resume;   // the GFXHUB kept its state over S0ix
  HubStatus status = HubStatus::kOk;
  bool gfx_enabled = false;
  const auto fail = [&](GmcStep step, HubStatus why) {
    *failed = step;
    if (gfx_enabled) gfxhub_.disable(vf);
    if (step >= GmcStep::kMmhub) mmhub_.disable(vf);
    return why;
  };
  // UTCL2 harvest before the GART is enabled.
  utcl2_mask_ = 0;
  if (gfx && utcl2_harvest_needed(id_.chip)) {
    status = gfxhub_.program_utcl2_harvest(c.shader_arrays, &utcl2_mask_);
    if (status != HubStatus::kOk) [[unlikely]] return fail(GmcStep::kUtcl2Harvest, status);
  }
  if (gfx) {
    status = gfxhub_.init(c.hub);
    if (status != HubStatus::kOk) [[unlikely]] return fail(GmcStep::kGfxhub, status);
    gfx_enabled = true;
  }
  status = mmhub_.init(c.hub);
  if (status != HubStatus::kOk) [[unlikely]] return fail(GmcStep::kMmhub, status);
  hdp_.init();
  hdp_.flush(c.direct_hdp_flush);
  status = mmhub_.set_fault_defaults(true);
  if (status == HubStatus::kOk && gfx) status = gfxhub_.set_fault_defaults(true);
  if (status != HubStatus::kOk) [[unlikely]] return fail(GmcStep::kFaultDefaults, status);
  status = mmhub_.flush(0);
  if (status != HubStatus::kOk) [[unlikely]] return fail(GmcStep::kMmhubFlush, status);
  if (gfx) {
    status = gfxhub_.flush(0);
    if (status != HubStatus::kOk) [[unlikely]] return fail(GmcStep::kGfxhubFlush, status);
  }
  return HubStatus::kOk;
}

void AmdNavi2xGmc::disable(bool virtual_function, bool s0ix_entry) {
  if (!s0ix_entry) gfxhub_.disable(virtual_function);
  mmhub_.disable(virtual_function);
}

const char* AmdNavi2xGmc::client_name(HubKind hub, bool write, uint32_t cid) const {
  return hub == HubKind::kGfx ? gfxhub_client_name(cid) : mmhub_client_name(id_.mmhub_clients, write, cid);
}

}  // namespace hardware::amd_navi2x
