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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace egd = reg::egd;
namespace ni = reg::ni;
namespace nid = reg::nid;

constexpr uint32_t kCrtcOffsets[McSave::kMaxCrtcs] = {0x0000, 0x0C00, 0x9800, 0xA400, 0xB000, 0xBC00};
constexpr uint32_t kMcBusyMask = 0x1F00;      // 6.3
constexpr uint32_t kPllControlStride = 0x40;  // NI_DCIO_UNIPHYn_PLL_CONTROL1
constexpr uint64_t kDpStreamPollUs = 1000, kDpStreamPolls = 32;

uint32_t crtc_count(const AmdEvergreenHardware& hw) {
  const uint32_t n = hw.chip.crtc_count();
  return n < McSave::kMaxCrtcs ? n : McSave::kMaxCrtcs;
}

// 12.4 step 3: the DIG front end of `crtc` when it feeds a DP SST back end that is running; false when there is none.
bool dp_sst_front_end(AmdEvergreenHardware& hw, uint32_t crtc, uint32_t* dig) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint32_t count = crtc_count(hw);
  for (uint32_t fe = 0; fe < count; ++fe) {
    const uint32_t cntl = mmio.read32(nid::kNiDigFeCntl + kCrtcOffsets[fe]);
    if (!nid::kNiDigFeCntl_NiDigSymclkFeOn.take(cntl) || nid::kNiDigFeCntl_NiDigSourceSelect.take(cntl) != crtc) continue;
    for (uint32_t be = 0; be < count; ++be) {
      const uint32_t be_cntl = mmio.read32(nid::kNiDigBeCntl + kCrtcOffsets[be]);
      if ((nid::kNiDigBeCntl_NiDigFeSourceSelect.take(be_cntl) & (1u << fe)) == 0) continue;
      if (nid::kNiDigBeCntl_NiDigFeDigMode.take(be_cntl) != nid::kNiDigBeCntl_NiDigModeDpSst) continue;
      const uint32_t en = mmio.read32(egd::kNiDigBeEnCntl + kCrtcOffsets[be]);
      const uint32_t on = egd::kNiDigBeEnCntl_NiDigBeEnCntlEnable.mask() | egd::kNiDigBeEnCntl_NiDigBeEnCntlSymbclkOn.mask();
      if ((en & on) != on) continue;
      const uint32_t pll = mmio.read32(egd::kNiDcioUniphy0PllControl1 + kPllControlStride * be);
      if (!egd::kNiDcioUniphy0PllControl1_NiDcioUniphy0PllControl1Enable.take(pll)) continue;
      *dig = fe;
      return true;
    }
  }
  return false;
}

void stop_dp_stream(AmdEvergreenHardware& hw, uint32_t dig) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint32_t offset = kCrtcOffsets[dig];
  mmio.clear_bits32(egd::kEvergreenDpVidStreamCntl + offset, egd::kEvergreenDpVidStreamCntl_EvergreenDpVidStreamCntlEnable.mask());
  const uint32_t status = egd::kEvergreenDpVidStreamCntl_EvergreenDpVidStreamStatus.mask();
  (void)mmio.poll32(egd::kEvergreenDpVidStreamCntl + offset, status, 0, hw.time, kDpStreamPollUs * kDpStreamPolls, kDpStreamPollUs);
  mmio.set_bits32(egd::kEvergreenDpSteerFifo + offset, egd::kEvergreenDpSteerFifo_EvergreenDpSteerFifoReset.mask());
}

// mc_stop step 2 and mc_resume step 4: the blanking (DCE6) or read-request disable (older) of a CRTC, under its update lock.
uint32_t blank_register(const AmdEvergreenChip& chip) {
  return chip.dce6() ? egd::kEvergreenCrtcBlankControl : egd::kEvergreenCrtcControl;
}
uint32_t blank_bit(const AmdEvergreenChip& chip) {
  return chip.dce6() ? egd::kEvergreenCrtcBlankControl_EvergreenCrtcBlankDataEn.mask()
                     : egd::kEvergreenCrtcControl_EvergreenCrtcDispReadRequestDisable.mask();
}

}  // namespace

uint32_t crtc_offset(uint32_t crtc) { return crtc < McSave::kMaxCrtcs ? kCrtcOffsets[crtc] : 0; }

VramInfo read_vram_info(AmdEvergreenHardware& hw) {
  driver::IRegisterSpace& mmio = hw.mmio;
  VramInfo info;
  const uint32_t ramcfg = mmio.read32(hw.chip.fusion() ? eg::kFusMcArbRamcfg : eg::kMcArbRamcfg);
  info.channel_bits = eg::kMcArbRamcfg_ChansizeOverride.take(ramcfg) ? 16 : (ramcfg & eg::kMcArbRamcfg_ChansizeMask) ? 64 : 32;
  info.channels = 1u << ((mmio.read32(eg::kMcSharedChmap) & eg::kMcSharedChmap_NoofchanMask) >> 12);
  info.bus_width = info.channels * info.channel_bits;
  const uint64_t memsize = mmio.read32(eg::kConfigMemsize);
  info.vram_bytes = hw.chip.fusion() ? memsize : memsize << 20;
  if (hw.chip.is(Family::Aruba)) info.vm_fb_offset = uint64_t{mmio.read32(ni::kFusMcVmFbOffset)} << 22;
  return info;
}

bool wait_for_mc_idle(AmdEvergreenHardware& hw) {
  return hw.mmio.poll32(eg::kSrbmStatus, kMcBusyMask, 0, hw.time, defs::kUsecTimeout, 1);
}

void wait_for_vblank(AmdEvergreenHardware& hw, uint32_t crtc) {
  if (crtc >= crtc_count(hw)) return;
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint32_t offset = kCrtcOffsets[crtc];
  if (!egd::kEvergreenCrtcControl_EvergreenCrtcMasterEn.take(mmio.read32(egd::kEvergreenCrtcControl + offset))) return;
  const uint32_t vblank = egd::kEvergreenCrtcStatus_EvergreenCrtcVBlank.mask();
  // The position is sampled on polls 0, 100, 200, ...: a CRTC whose position stops moving is not scanning out, so the wait ends.
  auto still_moving = [&](uint32_t poll, uint32_t* last) {
    if (poll % 100 != 0) return true;
    const uint32_t position = mmio.read32(egd::kEvergreenCrtcStatusPosition + offset);
    const bool moved = poll == 0 || position != *last;
    *last = position;
    return moved;
  };
  uint32_t last = 0;
  for (uint32_t poll = 0; (mmio.read32(egd::kEvergreenCrtcStatus + offset) & vblank) != 0; ++poll) {
    if (!still_moving(poll, &last)) return;
  }
  for (uint32_t poll = 0; (mmio.read32(egd::kEvergreenCrtcStatus + offset) & vblank) == 0; ++poll) {
    if (!still_moving(poll, &last)) return;
  }
}

bool wait_for_frame(AmdEvergreenHardware& hw, uint32_t crtc) {
  if (crtc >= crtc_count(hw)) return false;
  const uint32_t reg = eg::kCrtcStatusFrameCount + kCrtcOffsets[crtc];
  const uint32_t start = hw.mmio.read32(reg);
  return driver::IRegisterSpace::poll(hw.time, defs::kUsecTimeout, 1, [&] { return hw.mmio.read32(reg) != start; });
}

void mc_stop(AmdEvergreenHardware& hw, McSave* save) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const AmdEvergreenChip& chip = hw.chip;
  *save = McSave{};
  // Step 1.
  save->vga_render_control = mmio.read32(defs::kVgaRenderControl);
  save->vga_hdp_control = mmio.read32(defs::kVgaHdpControl);
  mmio.write32(defs::kVgaRenderControl, 0);
  // Steps 2-4.
  const uint32_t count = crtc_count(hw);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t offset = kCrtcOffsets[i];
    if (!egd::kEvergreenCrtcControl_EvergreenCrtcMasterEn.take(mmio.read32(egd::kEvergreenCrtcControl + offset))) continue;
    save->crtc_enabled[i] = true;
    const uint32_t reg = blank_register(chip) + offset;
    if ((mmio.read32(reg) & blank_bit(chip)) == 0) {
      wait_for_vblank(hw, i);
      mmio.write32(egd::kEvergreenCrtcUpdateLock + offset, 1);
      mmio.set_bits32(reg, blank_bit(chip));
      mmio.write32(egd::kEvergreenCrtcUpdateLock + offset, 0);
    }
    (void)wait_for_frame(hw, i);   // a CRTC whose counter does not move: nothing more to wait for
    uint32_t dig = 0;
    if (chip.dce5() && dp_sst_front_end(hw, i, &dig)) {
      stop_dp_stream(hw, dig);
      save->dp_streams_stopped |= 1u << dig;
    }
    // Step 4: the EFI workaround.
    mmio.write32(egd::kEvergreenCrtcUpdateLock + offset, 1);
    mmio.clear_bits32(egd::kEvergreenCrtcControl + offset, egd::kEvergreenCrtcControl_EvergreenCrtcMasterEn.mask());
    mmio.write32(egd::kEvergreenCrtcUpdateLock + offset, 0);
    save->crtc_enabled[i] = false;
  }
  // Step 5.
  save->mc_idle = wait_for_mc_idle(hw);
  const uint32_t blackout = mmio.read32(eg::kMcSharedBlackoutCntl);
  if ((blackout & eg::kMcSharedBlackoutCntl_BlackoutModeMask) != 1) {
    mmio.write32(eg::kBifFbEn, 0);
    mmio.write32(eg::kMcSharedBlackoutCntl, (blackout & ~eg::kMcSharedBlackoutCntl_BlackoutModeMask) | 1);
  }
  hw.time.delay_us(100);
  // Step 6.
  for (uint32_t i = 0; i < count; ++i) {
    if (!save->crtc_enabled[i]) continue;
    mmio.set_bits32(egd::kEvergreenGrphUpdate + kCrtcOffsets[i], egd::kEvergreenGrphUpdate_EvergreenGrphUpdateLock.mask());
    mmio.set_bits32(egd::kEvergreenMasterUpdateLock + kCrtcOffsets[i], 1);
  }
}

void mc_resume(AmdEvergreenHardware& hw, const McSave& save, uint64_t vram_start) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const AmdEvergreenChip& chip = hw.chip;
  const uint32_t count = crtc_count(hw);
  const uint32_t high = static_cast<uint32_t>(vram_start >> 32), low = static_cast<uint32_t>(vram_start);
  // Step 1.
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t offset = kCrtcOffsets[i];
    mmio.write32(egd::kEvergreenGrphPrimarySurfaceAddressHigh + offset, high);
    mmio.write32(egd::kEvergreenGrphSecondarySurfaceAddressHigh + offset, high);
    mmio.write32(egd::kEvergreenGrphPrimarySurfaceAddress + offset, low);
    mmio.write32(egd::kEvergreenGrphSecondarySurfaceAddress + offset, low);
  }
  mmio.write32(egd::kEvergreenVgaMemoryBaseAddressHigh, high);
  mmio.write32(egd::kEvergreenVgaMemoryBaseAddress, low);
  // Step 2.
  for (uint32_t i = 0; i < count; ++i) {
    if (!save.crtc_enabled[i]) continue;
    const uint32_t offset = kCrtcOffsets[i];
    mmio.clear_bits32(egd::kEvergreenMasterUpdateMode + offset, 0x7);
    mmio.clear_bits32(egd::kEvergreenGrphUpdate + offset, egd::kEvergreenGrphUpdate_EvergreenGrphUpdateLock.mask());
    mmio.clear_bits32(egd::kEvergreenMasterUpdateLock + offset, 1);
    const uint32_t pending = egd::kEvergreenGrphUpdate_EvergreenGrphSurfaceUpdatePending.mask();
    (void)mmio.poll32(egd::kEvergreenGrphUpdate + offset, pending, 0, hw.time, defs::kUsecTimeout, 1);
  }
  // Step 3.
  mmio.clear_bits32(eg::kMcSharedBlackoutCntl, eg::kMcSharedBlackoutCntl_BlackoutModeMask);
  mmio.write32(eg::kBifFbEn, eg::kBifFbEn_FbReadEn.mask() | eg::kBifFbEn_FbWriteEn.mask());
  // Step 4.
  for (uint32_t i = 0; i < count; ++i) {
    if (!save.crtc_enabled[i]) continue;
    const uint32_t offset = kCrtcOffsets[i];
    mmio.write32(egd::kEvergreenCrtcUpdateLock + offset, 1);
    mmio.clear_bits32(blank_register(chip) + offset, blank_bit(chip));
    mmio.write32(egd::kEvergreenCrtcUpdateLock + offset, 0);
    (void)wait_for_frame(hw, i);
  }
  // Step 5.
  mmio.write32(defs::kVgaHdpControl, save.vga_hdp_control);
  hw.time.delay_us(1000);
  mmio.write32(defs::kVgaRenderControl, save.vga_render_control);
}

bool mc_program(AmdEvergreenHardware& hw, const McLayout& layout) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const AmdEvergreenChip& chip = hw.chip;
  // Step 1.
  clear_hdp_surfaces(mmio);
  mmio.write32(eg::kHdpRegCoherencyFlushCntl, 0);
  // Step 2.
  McSave save;
  mc_stop(hw, &save);
  mmio.write32(defs::kVgaHdpControl, defs::kVgaMemoryDisable);
  // Step 3.
  const bool agp = layout.agp && !chip.cayman_path();
  const uint64_t low = agp && layout.gtt_start < layout.vram_start ? layout.gtt_start : layout.vram_start;
  const uint64_t high = agp && layout.gtt_end > layout.vram_end ? layout.gtt_end : layout.vram_end;
  mmio.write32(eg::kMcVmSystemApertureLowAddr, static_cast<uint32_t>(low >> 12));
  mmio.write32(eg::kMcVmSystemApertureHighAddr, static_cast<uint32_t>(high >> 12));
  mmio.write32(eg::kMcVmSystemApertureDefaultAddr, static_cast<uint32_t>(layout.vram_scratch >> 12));
  // Step 4.
  if (chip.fusion()) {
    uint32_t offset = mmio.read32(eg::kMcFusVmFbOffset) & 0x000FFFFF;
    offset |= static_cast<uint32_t>((layout.vram_end >> 20) & 0xF) << 24;
    offset |= static_cast<uint32_t>((layout.vram_start >> 20) & 0xF) << 20;
    mmio.write32(eg::kMcFusVmFbOffset, offset);
  }
  // Step 5.
  mmio.write32(eg::kMcVmFbLocation, (static_cast<uint32_t>((layout.vram_end >> 24) & 0xFFFF) << 16) |
                                        static_cast<uint32_t>((layout.vram_start >> 24) & 0xFFFF));
  // Step 6.
  mmio.write32(eg::kHdpNonsurfaceBase, static_cast<uint32_t>(layout.vram_start >> 8));
  mmio.write32(eg::kHdpNonsurfaceInfo, (2u << 7) | (1u << 30));
  mmio.write32(eg::kHdpNonsurfaceSize, 0x3FFFFFFF);
  // Step 7.
  if (agp) {
    mmio.write32(eg::kMcVmAgpTop, static_cast<uint32_t>(layout.gtt_end >> 16));
    mmio.write32(eg::kMcVmAgpBot, static_cast<uint32_t>(layout.gtt_start >> 16));
    mmio.write32(eg::kMcVmAgpBase, static_cast<uint32_t>(layout.agp_base >> 22));
  } else {
    mmio.write32(eg::kMcVmAgpBase, 0);
    mmio.write32(eg::kMcVmAgpTop, 0x0FFFFFFF);
    mmio.write32(eg::kMcVmAgpBot, 0x0FFFFFFF);
  }
  // Step 8.
  const bool idle = wait_for_mc_idle(hw);
  mc_resume(hw, save, layout.vram_start);
  mmio.clear_bits32(defs::kVgaRenderControl, defs::kVgaVstatusCntlMask);
  return save.mc_idle && idle;
}

}  // namespace hardware::amd_evergreen
