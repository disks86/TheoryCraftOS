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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

using namespace display_reg;

constexpr uint64_t kFbUnit = 1ull << 24;          // MC_VM_FB_LOCATION counts in 16 MiB
constexpr uint64_t kGttAlignment = 4096;          // 9.2: all sizes are multiples of 4 KiB
constexpr uint64_t kMcMask = 0xFFFFFFFFull;       // 3.3: a 32-bit MC address space
constexpr uint64_t kPollUs = 10;

// Waits until `ready` or `timeout_us`; counts a timeout in the save state (the reference carries on after each).
template <typename Ready>
void bounded_wait(AmdR600Mmio& mmio, uint64_t timeout_us, uint32_t* timeouts, Ready&& ready) {
  if (!driver::IRegisterSpace::poll(mmio.time(), timeout_us, kPollUs, ready)) [[unlikely]] ++*timeouts;
}

uint32_t crtc(uint32_t reg, uint32_t index) { return reg + index * kCrtc2Offset; }

}  // namespace

const char* memory_status_name(AmdR600MemoryStatus status) {
  switch (status) {
    case AmdR600MemoryStatus::Ok: return "ok";
    case AmdR600MemoryStatus::NoMemory: return "no video memory reported (CONFIG_MEMSIZE is 0)";
    case AmdR600MemoryStatus::DeviceLost: return "device lost (registers read all-ones)";
    case AmdR600MemoryStatus::NoGttRoom: return "no room for the GTT in the 32-bit MC space";
    case AmdR600MemoryStatus::BadAgp: return "AGP aperture outside the MC space";
  }
  return "unknown";
}

AmdR600MemoryStatus read_memory_config(AmdR600Mmio& mmio, uint64_t bar0_bytes, AmdR600MemoryConfig* out) {
  const AmdR600Chip& chip = mmio.chip();
  const AmdR600GenerationRegisters& regs = generation_registers(chip.generation());
  const uint32_t memsize = mmio.read(r6::kConfigMemsize);
  if (memsize == 0xFFFFFFFFu) [[unlikely]] return AmdR600MemoryStatus::DeviceLost;
  if (memsize == 0) [[unlikely]] return AmdR600MemoryStatus::NoMemory;
  AmdR600MemoryConfig config;
  config.ramcfg = mmio.read(regs.ramcfg);
  const bool override16 = chip.r7xx() ? r7::kMcArbRamcfg_ChansizeOverride.take(config.ramcfg) != 0
                                      : r6::kRamcfg_ChansizeOverride.take(config.ramcfg) != 0;
  const bool chansize = chip.r7xx() ? r7::kMcArbRamcfg_ChansizeMask.take(config.ramcfg) != 0
                                    : r6::kRamcfg_ChansizeMask.take(config.ramcfg) != 0;
  config.channel_bits = override16 ? 16 : chansize ? 64 : 32;
  const uint32_t chmap = mmio.read(r6::kChmap);   // CHMAP and MC_SHARED_CHMAP are both 0x2004 with the same field
  config.channels = 1u << r6::kChmap_NoofchanMask.take(chmap);
  config.vram_bytes = memsize;
  if (config.vram_bytes > kMaxVramBytes) {
    config.vram_bytes = kMaxVramBytes;
    config.vram_clamped = true;
  }
  config.visible_bytes = bar0_bytes < config.vram_bytes ? bar0_bytes : config.vram_bytes;
  if (chip.igp()) config.vram_base = uint64_t{mmio.read(regs.mc_fb_location) & 0xFFFF} << 24;
  *out = config;
  return AmdR600MemoryStatus::Ok;
}

AmdR600MemoryStatus choose_address_map(const AmdR600MemoryConfig& config, uint64_t gtt_bytes, const amd_radeon::AgpAperture* agp,
                                       AmdR600AddressMap* out) {
  AmdR600AddressMap map;
  const bool has_agp = agp && agp->size != 0;
  if (has_agp && (agp->base > kMcMask || agp->size - 1 > kMcMask - agp->base)) [[unlikely]] return AmdR600MemoryStatus::BadAgp;
  // The framebuffer range is in 16 MiB units (MC_VM_FB_LOCATION): the base is aligned down, the size taken as reported (CONFIG_MEMSIZE
  // is a multiple of 16 MiB on these boards; a smaller remainder is still inside the last unit).
  const uint64_t base = config.vram_base & ~(kFbUnit - 1);
  amd_radeon::place_vram(base, config.vram_bytes, config.visible_bytes, kMcMask, has_agp ? agp : nullptr, &map.layout);
  if (map.layout.vram_size == 0) [[unlikely]] return AmdR600MemoryStatus::NoMemory;
  if (!amd_radeon::place_gtt(gtt_bytes & ~(kGttAlignment - 1), kGttAlignment, kMcMask, has_agp ? agp : nullptr, &map.layout))
      [[unlikely]] {
    return AmdR600MemoryStatus::NoGttRoom;
  }
  map.agp = has_agp;
  map.agp_base = has_agp ? agp->base : 0;
  *out = map;
  return AmdR600MemoryStatus::Ok;
}

void clear_hdp_surfaces(AmdR600Mmio& mmio) {
  for (uint32_t slot = 0; slot < kHdpSurfaceSlots; ++slot) {
    const uint32_t first = kHdpSurfaceFirst + slot * kHdpSurfaceStride;
    for (uint32_t reg = 0; reg < 5; ++reg) mmio.write(first + reg * 4, 0);
  }
}

void mc_stop(AmdR600Mmio& mmio, AmdR600McSave* save) {
  *save = AmdR600McSave{};
  save->vga_render_control = mmio.read(kVgaRenderControl);
  save->vga_hdp_control = mmio.read(kVgaHdpControl);
  mmio.write(kVgaRenderControl, 0);
  for (uint32_t index = 0; index < 2; ++index) {
    const uint32_t control = mmio.read(crtc(kD1CrtcControl, index));
    if ((control & kCrtcEn) == 0) continue;
    save->crtc_enabled[index] = true;
    if ((control & kCrtcDispReadRequestDisable) == 0) {
      bounded_wait(mmio, kVblankWaitUs, &save->timeouts,
                   [&] { return (mmio.read(crtc(kD1CrtcStatus, index)) & kCrtcStatusVblank) != 0; });
      mmio.write(crtc(kD1CrtcUpdateLock, index), 1);
      mmio.write(crtc(kD1CrtcControl, index), mmio.read(crtc(kD1CrtcControl, index)) | kCrtcDispReadRequestDisable);
      mmio.write(crtc(kD1CrtcUpdateLock, index), 0);
    }
    const uint32_t frame = mmio.read(crtc(kD1CrtcFrameCount, index));
    bounded_wait(mmio, kFrameWaitUs, &save->timeouts, [&] { return mmio.read(crtc(kD1CrtcFrameCount, index)) != frame; });
    mmio.write(crtc(kD1CrtcUpdateLock, index), 1);
    mmio.write(crtc(kD1CrtcControl, index), mmio.read(crtc(kD1CrtcControl, index)) & ~kCrtcEn);
    mmio.write(crtc(kD1CrtcUpdateLock, index), 0);
    // As the mainline code does: the CRTC counts as not enabled from here, so resume leaves it off; mode setting brings it back.
    save->crtc_enabled[index] = false;
  }
  if (!mmio.wait_mc_idle()) [[unlikely]] ++save->timeouts;
  const uint32_t citf = generation_registers(mmio.chip().generation()).citf_cntl;
  const uint32_t blackout = mmio.read(citf);
  if ((blackout & kBlackoutMask) != kBlackoutMask) {
    mmio.write(kBifFbEn, 0);   // block CPU access to the framebuffer
    mmio.write(citf, blackout | kBlackoutMask);
    save->blackout_set = true;
  }
  mmio.time().delay_us(100);
  for (uint32_t index = 0; index < 2; ++index) {
    if (!save->crtc_enabled[index]) continue;
    mmio.set_bits(crtc(kD1GrphUpdate, index), kGrphUpdateLock);
    mmio.set_bits(crtc(kD1ModeMasterUpdateLock, index), 1);
  }
}

void mc_resume(AmdR600Mmio& mmio, AmdR600McSave* save, uint64_t vram_start) {
  const AmdR600Chip& chip = mmio.chip();
  const uint32_t low = static_cast<uint32_t>(vram_start);
  for (uint32_t index = 0; index < 2; ++index) {
    if (chip.r7xx()) {
      const uint32_t high = static_cast<uint32_t>(vram_start >> 32);
      mmio.write(index == 0 ? kD1GrphPrimarySurfaceAddressHigh : kD2GrphPrimarySurfaceAddressHigh, high);
      mmio.write(index == 0 ? kD1GrphSecondarySurfaceAddressHigh : kD2GrphSecondarySurfaceAddressHigh, high);
    }
    mmio.write(crtc(kD1GrphPrimarySurfaceAddress, index), low);
    mmio.write(crtc(kD1GrphSecondarySurfaceAddress, index), low);
  }
  mmio.write(kVgaMemoryBaseAddress, low);
  for (uint32_t index = 0; index < 2; ++index) {
    if (!save->crtc_enabled[index]) continue;
    (void)mmio.update(crtc(kD1ModeMasterUpdateMode, index), 0x7, 0x3);
    mmio.clear_bits(crtc(kD1GrphUpdate, index), kGrphUpdateLock);
    mmio.clear_bits(crtc(kD1ModeMasterUpdateLock, index), 1);
    bounded_wait(mmio, kFrameWaitUs, &save->timeouts,
                 [&] { return (mmio.read(crtc(kD1GrphUpdate, index)) & kGrphSurfaceUpdatePending) == 0; });
  }
  const uint32_t citf = generation_registers(chip.generation()).citf_cntl;
  mmio.write(citf, mmio.read(citf) & ~kBlackoutMask);
  mmio.write(kBifFbEn, 0x3);   // read and write enable
  save->blackout_set = false;
  for (uint32_t index = 0; index < 2; ++index) {
    if (!save->crtc_enabled[index]) continue;
    mmio.clear_bits(crtc(kD1CrtcControl, index), kCrtcDispReadRequestDisable);
    const uint32_t frame = mmio.read(crtc(kD1CrtcFrameCount, index));
    bounded_wait(mmio, kFrameWaitUs, &save->timeouts, [&] { return mmio.read(crtc(kD1CrtcFrameCount, index)) != frame; });
  }
  mmio.write(kVgaHdpControl, save->vga_hdp_control);
  mmio.time().delay_us(1000);
  mmio.write(kVgaRenderControl, save->vga_render_control);
}

AmdR600McProgramResult program_mc(AmdR600Mmio& mmio, const AmdR600AddressMap& map, uint64_t scratch_page_mc) {
  const AmdR600Chip& chip = mmio.chip();
  const AmdR600GenerationRegisters& regs = generation_registers(chip.generation());
  const amd_radeon::AddressLayout& layout = map.layout;
  AmdR600McProgramResult result;
  clear_hdp_surfaces(mmio);                                                         // step 1
  if (chip.r7xx()) mmio.posting_read(r6::kHdpDebug1);                              // step 2 (value unused)
  else mmio.write(r6::kHdpRegCoherencyFlushCntl, 0);
  AmdR600McSave save;
  mc_stop(mmio, &save);                                                             // step 3
  if (!mmio.wait_mc_idle()) [[unlikely]] ++result.timeouts;
  mmio.write(kVgaHdpControl, kVgaMemoryDisable);                                    // step 4
  uint64_t low = layout.vram_start, high = layout.vram_end;                         // step 5
  if (map.agp) {
    low = layout.gtt_start < low ? layout.gtt_start : low;
    high = layout.gtt_end > high ? layout.gtt_end : high;
  }
  mmio.write(regs.mc_aperture_low, static_cast<uint32_t>(low >> 12));
  mmio.write(regs.mc_aperture_high, static_cast<uint32_t>(high >> 12));
  mmio.write(regs.mc_aperture_default, static_cast<uint32_t>(scratch_page_mc >> 12));   // step 6
  mmio.write(regs.mc_fb_location, fb_location(layout.vram_start, layout.vram_end));      // step 7
  mmio.write(r6::kHdpNonsurfaceBase, static_cast<uint32_t>(layout.vram_start >> 8));    // step 8
  mmio.write(r6::kHdpNonsurfaceInfo, 2u << 7);
  mmio.write(r6::kHdpNonsurfaceSize, 0x3FFFFFFF);
  if (map.agp) {                                                                    // step 9
    const uint32_t shift = chip.r7xx() ? 16 : 22;
    mmio.write(regs.mc_agp_top, static_cast<uint32_t>(layout.gtt_end >> shift));
    mmio.write(regs.mc_agp_bot, static_cast<uint32_t>(layout.gtt_start >> shift));
    mmio.write(regs.mc_agp_base, static_cast<uint32_t>(map.agp_base >> 22));
  } else {
    mmio.write(regs.mc_agp_base, 0);
    mmio.write(regs.mc_agp_top, 0x0FFFFFFF);
    mmio.write(regs.mc_agp_bot, 0x0FFFFFFF);
  }
  if (!mmio.wait_mc_idle()) [[unlikely]] ++result.timeouts;                         // step 10
  mc_resume(mmio, &save, layout.vram_start);
  mmio.clear_bits(kVgaRenderControl, avivo::kVgaRenderControl_VgaVstatusCntlMask.mask());
  mmio.clear_bits(kD1VgaControl, avivo::kD1vgaControl_DvgaControlModeEnable.mask());
  mmio.clear_bits(kD2VgaControl, avivo::kD1vgaControl_DvgaControlModeEnable.mask());
  result.timeouts += save.timeouts;
  return result;
}

}  // namespace hardware::amd_r600
