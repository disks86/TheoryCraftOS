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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;

constexpr uint32_t kHdpSurfaceFirst = 0x2C14;    // five registers per slot: 0x2C14 .. 0x2C24
constexpr uint32_t kHdpSurfaceRegisters = 5;
constexpr uint32_t kHdpSurfaceStride = 0x18;
constexpr uint32_t kHdpNonsurfaceInfoValue = (2u << 7) | (1u << 30);
constexpr uint32_t kHdpNonsurfaceSizeValue = 0x3FFFFFFF;
constexpr uint32_t kNoAgp = 0x0FFFFFFF;
constexpr uint64_t kGranule = uint64_t{1} << 24;   // MC_VM_FB_LOCATION counts 16 MiB

void leave_blackout(AmdSiRegisterAccess& access, IAmdSiDisplayStop* display) {
  (void)access.update(g6::kMcSharedBlackoutCntl, kMcBlackoutModeMask, 0);
  access.write(g6::kBifFbEn, g6::kBifFbEn_FbReadEn.mask() | g6::kBifFbEn_FbWriteEn.mask());
  if (display) display->resume();
}

}  // namespace

void clear_hdp_surfaces(AmdSiRegisterAccess& access) {
  for (uint32_t slot = 0; slot < kHdpSurfaceSlots; ++slot) {
    for (uint32_t r = 0; r < kHdpSurfaceRegisters; ++r) access.write(kHdpSurfaceFirst + 4 * r + kHdpSurfaceStride * slot, 0);
  }
}

const char* mc_map_status_name(McMapStatus status) {
  switch (status) {
    case McMapStatus::Ok: return "ok";
    case McMapStatus::NoDisplayStop: return "no display stop";
    case McMapStatus::DisplayStopFailed: return "display stop failed";
    case McMapStatus::McBusy: return "memory controller busy";
    case McMapStatus::BadRange: return "bad range";
  }
  return "?";
}

McMapStatus mc_stop(AmdSiRegisterAccess& access, const ChipInfo& info, IAmdSiDisplayStop* display) {
  const bool with_display = has_display(info);
  if (with_display && !display) [[unlikely]] return McMapStatus::NoDisplayStop;
  IAmdSiDisplayStop* stop = with_display ? display : nullptr;
  if (stop && !stop->stop()) [[unlikely]] return McMapStatus::DisplayStopFailed;
  (void)access.update(g6::kMcSharedBlackoutCntl, kMcBlackoutModeMask, kMcBlackoutMode);
  access.write(g6::kBifFbEn, 0);
  if (!access.wait(g6::kSrbmStatus, kSrbmMcBusyMask, 0)) [[unlikely]] return McMapStatus::McBusy;
  return McMapStatus::Ok;
}

void mc_resume(AmdSiRegisterAccess& access, const ChipInfo& info, IAmdSiDisplayStop* display) {
  leave_blackout(access, has_display(info) ? display : nullptr);
}

McMapStatus program_mc_address_map(AmdSiRegisterAccess& access, const ChipInfo& info, const FbRange& vram, uint64_t scratch_page,
                                   IAmdSiDisplayStop* display) {
  const bool with_display = has_display(info);
  if (with_display && !display) [[unlikely]] return McMapStatus::NoDisplayStop;
  // MC_VM_FB_LOCATION holds 16 MiB granules of a 40-bit space: the range must start and end on granule edges.
  if (vram.end < vram.start || vram.end >= (uint64_t{1} << 40) || (vram.start & (kGranule - 1)) != 0 || ((vram.end + 1) & (kGranule - 1)) != 0)
      [[unlikely]] {
    return McMapStatus::BadRange;
  }
  if ((scratch_page & 0xFFF) != 0 || scratch_page < vram.start || scratch_page > vram.end) [[unlikely]] return McMapStatus::BadRange;
  IAmdSiDisplayStop* stop = with_display ? display : nullptr;

  clear_hdp_surfaces(access);                                                   // 1
  access.write(g6::kHdpRegCoherencyFlushCntl, 0);                               // 2
  const McMapStatus stopped = mc_stop(access, info, display);                  // 3, 4
  if (stopped == McMapStatus::McBusy) [[unlikely]] mc_resume(access, info, display);
  if (stopped != McMapStatus::Ok) [[unlikely]] return stopped;
  if (with_display) access.write(g6::kVgaHdpControl, g6::kVgaHdpControl_VgaMemoryDisable.mask());   // 5
  access.write(g6::kMcVmSystemApertureLowAddr, static_cast<uint32_t>(vram.start >> 12));            // 6
  access.write(g6::kMcVmSystemApertureHighAddr, static_cast<uint32_t>(vram.end >> 12));
  access.write(g6::kMcVmSystemApertureDefaultAddr, static_cast<uint32_t>(scratch_page >> 12));
  access.write(g6::kMcVmFbLocation, static_cast<uint32_t>(((vram.end >> 24) << 16) | ((vram.start >> 24) & 0xFFFF)));   // 7
  access.write(g6::kHdpNonsurfaceBase, static_cast<uint32_t>(vram.start >> 8));                                       // 8
  access.write(g6::kHdpNonsurfaceInfo, kHdpNonsurfaceInfoValue);
  access.write(g6::kHdpNonsurfaceSize, kHdpNonsurfaceSizeValue);
  access.write(g6::kMcVmAgpBase, 0);                                                                                   // 9
  access.write(g6::kMcVmAgpTop, kNoAgp);
  access.write(g6::kMcVmAgpBot, kNoAgp);
  const bool idle = access.wait(g6::kSrbmStatus, kSrbmMcBusyMask, 0);           // 10
  leave_blackout(access, stop);
  if (!idle) [[unlikely]] return McMapStatus::McBusy;
  if (stop) stop->disable_vga_renderer();                                        // 11
  return McMapStatus::Ok;
}

PostAction post_action(const ChipInfo& info, const PostFacts& facts) {
  const bool forced = (info.generation == Generation::Gfx7 && !info.apu && facts.smc_running) || (facts.apple && facts.mc_vm_fb_location == 0);
  if (forced) return PostAction::ResetAndPost;
  return card_posted(facts.any_crtc_enabled, facts.config_memsize) ? PostAction::None : PostAction::Post;
}

}  // namespace hardware::amd_si
