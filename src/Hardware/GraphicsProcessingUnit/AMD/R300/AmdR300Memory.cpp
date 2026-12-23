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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"

namespace hardware::amd_r300 {

using namespace mem_reg;

namespace {

constexpr uint64_t kFourGiB = 1ull << 32;
constexpr uint64_t kSideportSkip = 128 * kMiB;
constexpr uint64_t kChipsetGartMin = 32 * kMiB, kChipsetGartMax = 2048 * kMiB;

uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }
uint64_t max64(uint64_t a, uint64_t b) { return a > b ? a : b; }

}  // namespace

bool size_memory(AmdR300Access& access, const MemoryInputs& inputs, MemoryInfo* out) {
  const AmdR300Chip& chip = access.chip();
  MemoryInfo info;
  const uint64_t aper = access.read(kConfigAperSize);

  // Step 1: the CPU-accessible size.
  if (chip.first_generation_host_interface()) {
    if (chip.bus_facts().multifunction) {
      info.aperture_size = aper;
    } else {
      info.aperture_size = (access.read(kHostPathCntl) & kHdpAperCntl) != 0 ? aper * 2 : aper;
    }
  } else {
    access.set_bits(kHostPathCntl, kHdpAperCntl);
    info.aperture_size = aper * 2;
  }
  if (inputs.bar0_size != 0) info.aperture_size = min64(info.aperture_size, inputs.bar0_size);

  switch (chip.group()) {
    case Group::Rs400: {
      // Step 3: the stolen memory from NB_TOM; the frame buffer's address is fixed at its start.
      const uint32_t tom = access.read(kNbTom);
      const uint32_t start = tom & 0xFFFFu, top = tom >> 16;
      if (top < start) [[unlikely]] return false;
      info.real_size = static_cast<uint64_t>(top - start + 1) << 16;
      access.write(kConfigMemsize, static_cast<uint32_t>(info.real_size));
      info.memsize_written = true;
      info.igp_base = static_cast<uint64_t>(start) << 16;
      info.mc_size = info.real_size;
      break;
    }
    case Group::Rs600:
    case Group::Rs690: {
      // Steps 4 and 5: the size the BIOS wrote, the base it chose (kept); visible through BAR 0.
      info.real_size = access.read(kConfigMemsize);
      const uint32_t fb = access.mc_read(chip.group() == Group::Rs600 ? kRs600McFbLocation : kRs690McFbLocation);
      info.igp_base = static_cast<uint64_t>(fb & 0xFFFFu) << 16;
      if (chip.group() == Group::Rs690 && inputs.sideport_present && info.real_size == 384 * kMiB) {
        info.igp_base += kSideportSkip;
        info.real_size -= kSideportSkip;
      }
      info.mc_size = info.real_size;
      if (inputs.bar0_size != 0) info.aperture_size = inputs.bar0_size;
      break;
    }
    default: {
      // Step 2: discrete parts.
      info.real_size = access.read(kConfigMemsize);
      if (info.real_size == 0) {
        info.real_size = 8 * kMiB;
        access.write(kConfigMemsize, static_cast<uint32_t>(info.real_size));
        info.memsize_written = true;
      }
      info.mc_size = max64(info.real_size, max64(aper, inputs.bar0_size));
      break;
    }
  }
  if (info.real_size == 0) [[unlikely]] return false;

  // Step 6.
  if (inputs.user_limit != 0) info.real_size = min64(info.real_size, inputs.user_limit);
  info.visible_size = min64(info.real_size, info.aperture_size);
  info.bus_width_bits = memory_bus_width(access);
  *out = info;
  return true;
}

uint32_t memory_bus_width(AmdR300Access& access) {
  const AmdR300Chip& chip = access.chip();
  switch (chip.group()) {
    case Group::R300:
    case Group::R400: {
      static constexpr uint16_t kWidths[4] = {64, 128, 256, 128};
      return kWidths[access.read(kMemCntl) & 3u];
    }
    case Group::Rv515: return (access.mc_read(kRv515McCntl) & 3u) == 0 ? 64u : 128u;
    case Group::R520: {
      const uint32_t cntl = access.mc_read(kR520McCntl0);
      static constexpr uint16_t kWidths[4] = {32, 64, 128, 256};
      const uint32_t width = kWidths[(cntl >> 24) & 3u];
      return (cntl & (1u << 23)) != 0 ? width * 2 : width;
    }
    default: return 128;   // IGPs: 128-bit DDR
  }
}

IgpClocks igp_clocks(const IgpSystemInfo& info, uint32_t bios_default_mclk_10khz) {
  IgpClocks clocks;
  if (info.crev == 1) {
    clocks.sideport_mclk_mhz = info.boot_memory_clock_10khz / 100;
    clocks.system_mclk_mhz = info.k8_memory_clock_mhz != 0 ? info.k8_memory_clock_mhz
                             : bios_default_mclk_10khz / 100 != 0 ? bios_default_mclk_10khz / 100
                                                                  : 400u;
    clocks.ht_clk_mhz = info.fsb_clock_mhz;
    clocks.ht_width = info.ht_link_width;
  } else if (info.crev == 2) {
    clocks.sideport_mclk_mhz = info.boot_sideport_clock_10khz / 100;
    const uint32_t uma = info.boot_uma_clock_10khz != 0 ? info.boot_uma_clock_10khz
                         : bios_default_mclk_10khz != 0 ? bios_default_mclk_10khz
                                                        : 66700u;
    clocks.system_mclk_mhz = uma / 100;
    clocks.ht_clk_mhz = info.ht_link_freq_10khz / 100;
    clocks.ht_width = info.min_ht_link_width;
  } else {
    clocks.sideport_mclk_mhz = 200, clocks.system_mclk_mhz = 200, clocks.ht_clk_mhz = 1000, clocks.ht_width = 8;
  }
  clocks.k8_bandwidth = clocks.system_mclk_mhz * 4;
  clocks.ht_bandwidth = clocks.ht_clk_mhz * clocks.ht_width / 5;
  clocks.sideport_bandwidth = clocks.sideport_mclk_mhz * 14 / 10;
  return clocks;
}

uint64_t chipset_gart_size(uint64_t requested) {
  const bool power_of_two = requested != 0 && (requested & (requested - 1)) == 0;
  return power_of_two && requested >= kChipsetGartMin && requested <= kChipsetGartMax ? requested : kChipsetGartMin;
}

uint32_t chipset_gart_size_code(uint64_t size) {
  // 32 MiB -> 0 ... 2 GiB -> 6.
  const uint64_t units = chipset_gart_size(size) / kChipsetGartMin;
  return static_cast<uint32_t>(63 - __builtin_clzll(units));
}

LayoutError compute_layout(const AmdR300Chip& chip, const MemoryInputs& inputs, const MemoryInfo& info, AddressLayout* out) {
  AddressLayout layout;
  layout.real_size = info.real_size;
  layout.mc_size = info.mc_size;
  switch (chip.group()) {
    case Group::R300:
    case Group::R400: layout.vram_start = inputs.bar0_base; break;
    case Group::Rv515:
    case Group::R520: layout.vram_start = 0; break;
    default: layout.vram_start = info.igp_base; break;
  }
  if (layout.mc_size == 0 || layout.vram_start >= kFourGiB) [[unlikely]] return LayoutError::BadInputs;

  const bool agp = chip.gart_kind() == GartKind::Agp;
  const bool beyond_4g = layout.mc_size > kFourGiB - layout.vram_start;
  const bool overlaps_agp = agp && inputs.agp_size != 0 && layout.vram_start < inputs.agp_base + inputs.agp_size &&
                            inputs.agp_base < layout.vram_start + layout.mc_size;
  if (beyond_4g || overlaps_agp) {
    if (inputs.bar0_size == 0 || inputs.bar0_size > kFourGiB - layout.vram_start) [[unlikely]] return LayoutError::BadInputs;
    layout.mc_size = inputs.bar0_size;
    layout.real_size = min64(layout.real_size, inputs.bar0_size);
    layout.cut_to_bar = true;
  }
  layout.vram_end = layout.vram_start + layout.mc_size - 1;

  if (agp) {
    if (inputs.agp_size == 0 || inputs.agp_base >= kFourGiB || inputs.agp_size > kFourGiB - inputs.agp_base) [[unlikely]] return LayoutError::BadInputs;
    layout.gtt_start = inputs.agp_base;
    layout.gtt_size = inputs.agp_size;
    layout.gtt_end = inputs.agp_base + inputs.agp_size - 1;
    *out = layout;
    return LayoutError::Ok;
  }

  const bool chipset = chip.gart_kind() == GartKind::Chipset;
  uint64_t size = chipset ? chipset_gart_size(inputs.gart_size) : inputs.gart_size;
  if (size == 0) [[unlikely]] return LayoutError::BadInputs;
  for (;;) {
    const uint64_t align = chipset ? size - 1 : 0;
    const uint64_t after = (0xFFFFFFFFull - layout.vram_end + align) & ~align;
    const uint64_t before = layout.vram_start & ~align;
    const bool use_before = before > after;
    const uint64_t room = use_before ? before : after;
    if (size > room && chipset) {
      // The chipset GART must stay a power of two of at least 32 MiB and aligned to its size: halve and try again.
      if (size <= kChipsetGartMin) [[unlikely]] return LayoutError::NoRoomForGart;
      size /= 2;
      continue;
    }
    size = min64(size, room);
    if (size == 0) [[unlikely]] return LayoutError::NoRoomForGart;
    layout.gtt_start = use_before ? (layout.vram_start & ~align) - size : (layout.vram_end + 1 + align) & ~align;
    break;
  }
  layout.gtt_size = size;
  layout.gtt_end = layout.gtt_start + size - 1;
  if (layout.gtt_end >= kFourGiB) [[unlikely]] return LayoutError::NoRoomForGart;
  *out = layout;
  return LayoutError::Ok;
}

bool wait_vertical_blank(AmdR300Access& access, uint32_t crtc) {
  if (crtc > 1) [[unlikely]] return false;
  const bool avivo = access.chip().avivo();
  uint32_t status_reg, line_reg;
  if (avivo) {
    const uint32_t offset = crtc * kCrtcStride;
    if ((access.read(kD1CrtcControl + offset) & kAvivoCrtcEn) == 0) return true;
    status_reg = kD1CrtcStatus + offset;
    line_reg = kD1CrtcStatusPosition + offset;
  } else {
    if ((access.read(crtc == 0 ? kCrtcGenCntl : kCrtc2GenCntl) & kCrtcEn) == 0) return true;
    status_reg = crtc == 0 ? kCrtcStatus : kCrtc2Status;
    line_reg = crtc == 0 ? kCrtcVlineCrntVline : kCrtc2VlineCrntVline;
  }
  // The scan line: bits 26:16 of the legacy register; the whole position register on AVIVO (vertical and horizontal both move while
  // the CRTC scans, so two equal reads still mean it is stopped).
  auto line = [&] { return avivo ? access.read(line_reg) : (access.read(line_reg) >> 16) & 0x7FFu; };
  auto stalled = [&] { return line() == line(); };
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const uint32_t wanted = pass == 0 ? 0u : 1u;   // first leave the current blank, then wait for the next one
    uint32_t i = 0;
    while ((access.read(status_reg) & 1u) != wanted) {
      if (++i % 100 == 0 && stalled()) return false;
    }
  }
  return true;
}

void AmdR300MemoryController::legacy_display_stop(LegacyDisplaySave* save) {
  const bool two = access_.chip().crtc_count() >= 2;
  access_.write(kCpCsqCntl, 0);
  save->genmo = access_.read8(kGenmoWt);
  save->crtc_ext = access_.read(kCrtcExtCntl);
  save->crtc_gen = access_.read(kCrtcGenCntl);
  save->cur_offset = access_.read(kCurOffset);
  if (two) {
    save->crtc2_gen = access_.read(kCrtc2GenCntl);
    save->cur2_offset = access_.read(kCur2Offset);
  }
  access_.write8(kGenmoWt, static_cast<uint8_t>(save->genmo & ~kGenmoVgaRamEn));
  access_.write(kCurOffset, save->cur_offset | kCurLock);
  access_.write(kCrtcExtCntl, save->crtc_ext | kCrtcDisplayDis);
  access_.write(kCrtcGenCntl, (save->crtc_gen & ~kCrtcCurEn) | kCrtcDispReqEnB);
  access_.clear_bits(kOv0ScaleCntl, kOv0Enable);
  access_.write(kCurOffset, save->cur_offset & ~kCurLock);
  if (two) {
    access_.write(kCur2Offset, save->cur2_offset | kCurLock);
    access_.write(kCrtc2GenCntl, (save->crtc2_gen & ~kCrtcCurEn) | kCrtc2DisplayDis | kCrtcDispReqEnB);
    access_.write(kCur2Offset, save->cur2_offset & ~kCurLock);
  }
}

Wait AmdR300MemoryController::legacy_mc_program() {
  const bool rs400 = access_.chip().group() == Group::Rs400;
  if (!rs400) {
    if (agp_) {
      access_.write(kMcAgpLocation, location_value(layout_.gtt_start, layout_.gtt_end));
      access_.write(kAgpBase, static_cast<uint32_t>(agp_base_));
      access_.write(kAgpBase2, static_cast<uint32_t>(agp_base_ >> 32) & 0xFFu);
    } else {
      access_.write(kMcAgpLocation, 0x0FFFFFFFu);
      access_.write(kAgpBase, 0);
      access_.write(kAgpBase2, 0);
    }
  }
  const Wait idle = access_.wait_mc_idle();
  access_.write(kMcFbLocation, location_value(layout_.vram_start, layout_.vram_end));
  return idle;
}

void AmdR300MemoryController::legacy_display_resume(const LegacyDisplaySave& save) {
  const bool two = access_.chip().crtc_count() >= 2;
  const uint32_t base = static_cast<uint32_t>(layout_.vram_start);
  access_.write(kDisplayBaseAddr, base);
  if (two) access_.write(kCrtc2DisplayBaseAddr, base);
  access_.write8(kGenmoWt, save.genmo);
  access_.write(kCrtcExtCntl, save.crtc_ext);
  access_.write(kCrtcGenCntl, save.crtc_gen);
  if (two) access_.write(kCrtc2GenCntl, save.crtc2_gen);
}

uint32_t AmdR300MemoryController::wait_frame_change(uint32_t crtc) {
  const uint32_t reg = kD1CrtcFrameCount + crtc * kCrtcStride;
  const uint32_t start = access_.read(reg);
  return access_.poll([&] { return access_.read(reg) != start; }) != Wait::Ok;
}

uint32_t AmdR300MemoryController::avivo_display_stop(AvivoDisplaySave* save) {
  uint32_t timeouts = 0;
  save->vga_render = access_.read(kVgaRenderControl);
  save->vga_hdp = access_.read(kVgaHdpControl);
  access_.write(kVgaRenderControl, 0);
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    const uint32_t offset = crtc * kCrtcStride;
    save->crtc_enabled[crtc] = false;
    const uint32_t control = access_.read(kD1CrtcControl + offset);
    if ((control & kAvivoCrtcEn) == 0) continue;
    if ((control & kDispReadRequestDisable) == 0) {
      (void)wait_vertical_blank(access_, crtc);
      access_.write(kD1CrtcUpdateLock + offset, 1);
      access_.set_bits(kD1CrtcControl + offset, kDispReadRequestDisable);
      access_.write(kD1CrtcUpdateLock + offset, 0);
    }
    timeouts += wait_frame_change(crtc);
    // Turned off unconditionally (firmware may leave an EFI frame buffer scanning) and recorded as disabled: the display stays off
    // until the next mode set.
    access_.write(kD1CrtcUpdateLock + offset, 1);
    access_.clear_bits(kD1CrtcControl + offset, kAvivoCrtcEn);
    access_.write(kD1CrtcUpdateLock + offset, 0);
  }
  timeouts += access_.wait_mc_idle() != Wait::Ok;
  access_.time().delay_us(100);
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    if (!save->crtc_enabled[crtc]) continue;
    const uint32_t offset = crtc * kCrtcStride;
    if ((access_.read(kD1GrphUpdate + offset) & kGrphUpdateLock) == 0) access_.set_bits(kD1GrphUpdate + offset, kGrphUpdateLock);
    if ((access_.read(kD1ModeMasterUpdateLock + offset) & 1u) == 0) access_.set_bits(kD1ModeMasterUpdateLock + offset, 1u);
  }
  return timeouts;
}

Wait AmdR300MemoryController::avivo_mc_program() {
  const Wait idle = access_.wait_mc_idle();
  const uint32_t fb = location_value(layout_.vram_start, layout_.vram_end);
  const uint32_t hdp = static_cast<uint32_t>(layout_.vram_start >> 16);
  const uint32_t agp_location = agp_ ? location_value(layout_.gtt_start, layout_.gtt_end) : 0xFFFFFFFFu;
  const uint32_t agp_base = agp_ ? static_cast<uint32_t>(agp_base_) : 0u;
  const uint32_t agp_base2 = agp_ ? static_cast<uint32_t>(agp_base_ >> 32) & 0xFFu : 0u;
  switch (access_.chip().group()) {
    case Group::Rv515:
      access_.write(kConfigMemsize, static_cast<uint32_t>(layout_.real_size));
      access_.mc_write(kRv515McFbLocation, fb);
      access_.write(kHdpFbLocation, hdp);
      access_.mc_write(kRv515McAgpLocation, agp_location);
      access_.mc_write(kRv515McAgpBase, agp_base);
      access_.mc_write(kRv515McAgpBase2, agp_base2);
      break;
    case Group::R520:
      access_.mc_write(kR520McFbLocation, fb);
      access_.write(kHdpFbLocation, hdp);
      access_.mc_write(kR520McAgpLocation, agp_location);
      access_.mc_write(kR520McAgpBase, agp_base);
      access_.mc_write(kR520McAgpBase2, agp_base2);
      break;
    case Group::Rs600:
      access_.mc_write(kRs600McAgpLocation, 0x0FFFFFFFu);
      access_.mc_write(kRs600McAgpBase, 0);
      access_.mc_write(kRs600McAgpBase2, 0);
      access_.mc_write(kRs600McFbLocation, fb);
      access_.write(kHdpFbLocation, hdp);
      break;
    case Group::Rs690:
      access_.mc_write(kRs690McFbLocation, fb);
      access_.write(kHdpFbLocation, hdp);
      break;
    default: break;
  }
  return idle;
}

uint32_t AmdR300MemoryController::avivo_display_resume(const AvivoDisplaySave& save) {
  uint32_t timeouts = 0;
  const uint32_t base = static_cast<uint32_t>(layout_.vram_start);
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    const uint32_t offset = crtc * kCrtcStride;
    access_.write(kD1GrphPrimarySurfaceAddress + offset, base);
    access_.write(kD1GrphSecondarySurfaceAddress + offset, base);
  }
  access_.write(kVgaMemoryBaseAddress, base);
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    if (!save.crtc_enabled[crtc]) continue;
    const uint32_t offset = crtc * kCrtcStride;
    const uint32_t mode = access_.read(kD1ModeMasterUpdateMode + offset);
    if ((mode & 7u) != 3u) access_.write(kD1ModeMasterUpdateMode + offset, (mode & ~7u) | 3u);
    access_.clear_bits(kD1GrphUpdate + offset, kGrphUpdateLock);
    access_.clear_bits(kD1ModeMasterUpdateLock + offset, 1u);
    timeouts += access_.poll([&] { return (access_.read(kD1GrphUpdate + offset) & kGrphSurfaceUpdatePending) == 0; }) != Wait::Ok;
  }
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    if (!save.crtc_enabled[crtc]) continue;
    access_.clear_bits(kD1CrtcControl + crtc * kCrtcStride, kDispReadRequestDisable);
    timeouts += wait_frame_change(crtc);
  }
  access_.write(kVgaHdpControl, save.vga_hdp);
  access_.time().delay_us(1000);
  access_.write(kVgaRenderControl, save.vga_render);
  return timeouts;
}

Wait AmdR300MemoryController::program() {
  if (access_.chip().legacy_display()) {
    LegacyDisplaySave save;
    legacy_display_stop(&save);
    const Wait idle = legacy_mc_program();
    legacy_display_resume(save);
    return idle;
  }
  AvivoDisplaySave save;
  (void)avivo_display_stop(&save);
  const Wait idle = avivo_mc_program();
  (void)avivo_display_resume(save);
  return idle;
}

}  // namespace hardware::amd_r300
