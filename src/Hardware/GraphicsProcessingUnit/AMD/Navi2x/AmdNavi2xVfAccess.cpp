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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVfAccess.hpp"

namespace hardware::amd_navi2x {

namespace gc = reg::gc;
using amd_core::RlcgStatus;
using amd_core::VfPath;

const char* vf_access_status_name(VfAccessStatus status) {
  switch (status) {
    case VfAccessStatus::kOk: return "ok";
    case VfAccessStatus::kNoRlc: return "no RLC interface";
    case VfAccessStatus::kNoKiq: return "no KIQ";
    case VfAccessStatus::kRlcFailed: return "RLC exchange failed";
    case VfAccessStatus::kKiqFailed: return "KIQ request failed";
    case VfAccessStatus::kBadRequest: return "bad request";
  }
  return "unknown";
}

AmdNavi2xVfAccess::AmdNavi2xVfAccess(AmdNavi2xGfx& gfx, amd_core::IpVersion gc_version, const VfAccessConfig& config,
                                     amd_core::AmdCoreKiq* kiq)
    : gfx_(gfx), config_(config), kiq_(kiq) {
  if (!amd_core::sriov_is_vf(config.caps)) return;   // bare metal and passed-through functions never use the RLC
  interface_ = amd_core::rlc_interface(gc_version, config.host_supports_rlcg);
  if (interface_ != amd_core::RlcInterface::kRlcg) [[unlikely]] return;
  const uint32_t bases[3] = {gfx.word(reg::Reg{0, 0, 0}), gfx.word(reg::Reg{1, 0, 0}), gfx.word(reg::Reg{2, 0, 0})};
  amd_core::RlcgRegisters r;
  if (!amd_core::rlcg_registers(gc_version, ArrayView<const uint32_t>(bases, 3), &r)) [[unlikely]] return;
  // 7.6: GC 10.3.0 rings the RLC through RLC_SPARE_INT_0, the other GC 10.3 versions through RLC_SPARE_INT. The two tables must agree,
  // as must the scratch registers and the selection registers.
  const bool navi21 = gc_version.major == 10 && gc_version.minor == 3 && gc_version.revision == 0;
  const uint32_t spare = gfx.word(navi21 ? gc::kRlcSpareInt0SiennaCichlid : gc::kRlcSpareInt);
  if (r.spare_int != spare || r.scratch0 != gfx.word(gc::kScratchReg0) || r.scratch1 != gfx.word(gc::kScratchReg1) ||
      r.scratch2 != gfx.word(gc::kScratchReg2) || r.scratch3 != gfx.word(gc::kScratchReg3) || r.grbm_gfx_cntl != gfx.word(gc::kGrbmGfxCntl) ||
      r.grbm_gfx_index != gfx.word(gc::kGrbmGfxIndex)) [[unlikely]] {
    return;
  }
  registers_ = r;
  rlcg_.emplace(gfx.mmio(), r);
}

amd_core::VfRoute AmdNavi2xVfAccess::route(amd_core::RegisterClass register_class, bool write, bool marked_for_rlc) const {
  amd_core::VfAccess access;
  access.register_class = register_class;
  access.write = write;
  access.marked_for_rlc = marked_for_rlc;
  return amd_core::vf_route(config_.caps, config_.features, interface_, access);
}

VfAccessStatus AmdNavi2xVfAccess::write(uint32_t reg, uint32_t value, amd_core::RegisterClass register_class, bool marked_for_rlc) {
  const amd_core::VfRoute r = route(register_class, true, marked_for_rlc);
  switch (r.path) {
    case VfPath::kDirect:
      gfx_.mmio().write(reg, value);
      return VfAccessStatus::kOk;
    case VfPath::kRlc: {
      if (!rlcg_) [[unlikely]] return VfAccessStatus::kNoRlc;
      const RlcgStatus s = rlcg_->write(reg, value, r.command);
      if (s == RlcgStatus::kBadRequest) [[unlikely]] return VfAccessStatus::kBadRequest;
      return s == RlcgStatus::kOk ? VfAccessStatus::kOk : VfAccessStatus::kRlcFailed;
    }
    case VfPath::kKiq:
      if (kiq_ == nullptr) [[unlikely]] return VfAccessStatus::kNoKiq;
      return kiq_->write_register(reg, value) == amd_core::KiqStatus::kOk ? VfAccessStatus::kOk : VfAccessStatus::kKiqFailed;
  }
  return VfAccessStatus::kBadRequest;
}

VfAccessStatus AmdNavi2xVfAccess::read(uint32_t reg, uint32_t* value, amd_core::RegisterClass register_class) {
  const amd_core::VfRoute r = route(register_class, false, false);
  switch (r.path) {
    case VfPath::kDirect:
      *value = gfx_.mmio().read(reg);
      return VfAccessStatus::kOk;
    case VfPath::kRlc: {
      if (!rlcg_) [[unlikely]] return VfAccessStatus::kNoRlc;
      const RlcgStatus s = rlcg_->read(reg, value);
      if (s == RlcgStatus::kBadRequest) [[unlikely]] return VfAccessStatus::kBadRequest;
      return s == RlcgStatus::kOk ? VfAccessStatus::kOk : VfAccessStatus::kRlcFailed;
    }
    case VfPath::kKiq:
      if (kiq_ == nullptr) [[unlikely]] return VfAccessStatus::kNoKiq;
      return kiq_->read_register(reg, value) == amd_core::KiqStatus::kOk ? VfAccessStatus::kOk : VfAccessStatus::kKiqFailed;
  }
  return VfAccessStatus::kBadRequest;
}

}  // namespace hardware::amd_navi2x
