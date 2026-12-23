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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Overlay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

constexpr uint32_t pack16(int32_t high, int32_t low) {
  return (static_cast<uint32_t>(high) & 0xffffu) << 16 | (static_cast<uint32_t>(low) & 0xffffu);
}

// Whether the surface fits VRAM: `rows` lines of `pitch` bytes from `offset`.
bool fits_vram(uint64_t offset, uint64_t pitch, uint64_t rows, uint64_t vram) {
  const uint64_t bytes = pitch * rows;
  return offset <= vram && bytes <= vram - offset;
}

}  // namespace

int32_t nv_evo_overlay_sin(uint32_t degrees, int32_t scale) {
  const uint32_t d = degrees % 360u;
  const bool negative = d >= 180u;
  const int64_t x = negative ? d - 180u : d;
  const int64_t q = x * (180 - x);
  const int64_t value = int64_t{scale} * 4 * q / (40500 - q);
  return static_cast<int32_t>(negative ? -value : value);
}

uint32_t nv_evo_pvideo_luminance(uint16_t brightness, uint16_t contrast) {
  return pack16(int32_t{brightness} - 512, contrast);
}

uint32_t nv_evo_pvideo_chrominance(uint16_t saturation, uint16_t hue) {
  return pack16(nv_evo_overlay_sin(hue, saturation), nv_evo_overlay_sin(nv_evo_overlay_cos_degrees(hue), saturation));
}

NvEvoPvideo::NvEvoPvideo(driver::IRegisterSpace& bar0, const NvEvoNv04Config& config, uint64_t vram_bytes)
    : bar0_(bar0), config_(config), vram_bytes_(vram_bytes) {}

NvEvoStatus NvEvoPvideo::show(const NvEvoOverlayFrame& f) {
  const bool sizes = f.src_width != 0 && f.src_height != 0 && f.dst_width != 0 && f.dst_height != 0;
  const uint32_t shift = config_.nv30() ? 1u : 3u;   // the deepest downscale (13.1)
  const bool scale_ok = sizes && f.dst_width >= (f.src_width >> shift) && f.dst_height >= (f.src_height >> shift);
  const bool pitch_ok = f.pitch != 0 && f.pitch <= 0xffff && (!f.planar || (f.pitch & 1u) == 0);
  const bool controls_ok = f.brightness <= 1024 && f.contrast <= 8191 && f.saturation <= 8191 && f.hue < 360;
  const bool chip_ok = config_.nv10() && f.head < config_.heads;
  if (!chip_ok || !scale_ok || !pitch_ok || !controls_ok) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool luma_fits = fits_vram(f.offset, f.pitch, f.src_height, vram_bytes_);
  const bool chroma_fits = !f.planar || fits_vram(f.uv_offset, f.pitch, (f.src_height + 1u) / 2u, vram_bytes_);
  if (!luma_fits || !chroma_fits || vram_bytes_ == 0) [[unlikely]] return NvEvoStatus::BadArgument;

  using namespace nv04::pvideo;
  const uint32_t b = next_buffer();
  const uint32_t o = b * 4;
  const uint32_t limit = static_cast<uint32_t>(vram_bytes_ - 1);
  bar0_.write32(kUvBase + o, 0);
  bar0_.write32(kUvLimit + o, limit);
  if (f.planar) bar0_.write32(kUvOffset + o, f.uv_offset);
  bar0_.write32(kBase + o, 0);
  bar0_.write32(kLimit + o, limit);
  bar0_.write32(kLuminance + o, nv_evo_pvideo_luminance(f.brightness, f.contrast));
  bar0_.write32(kChrominance + o, nv_evo_pvideo_chrominance(f.saturation, f.hue));
  bar0_.write32(kOffset + o, f.offset);
  bar0_.write32(kSizeIn + o, pack16(f.src_height, f.src_width));
  bar0_.write32(kPointIn + o, 0);
  bar0_.write32(kDsDx + o, static_cast<uint32_t>((uint64_t{f.src_width} << 20) / f.dst_width));
  bar0_.write32(kDtDy + o, static_cast<uint32_t>((uint64_t{f.src_height} << 20) / f.dst_height));
  bar0_.write32(kPointOut + o, pack16(f.dst_y, f.dst_x));
  bar0_.write32(kSizeOut + o, pack16(f.dst_height, f.dst_width));
  if (f.color_key) bar0_.write32(kColorKey, f.key & 0xffffffu);
  const uint32_t format = f.pitch | (f.planar ? kFormatPlanar : 0u) | (f.yuyv ? kFormatYuyv : 0u) | (f.color_key ? kFormatColorKey : 0u) |
                          (f.bt709 ? kFormatBt709 : 0u);
  bar0_.write32(kFormat + o, format);
  bar0_.write32(kStop, 0);
  bar0_.write32(kBuffer, b != 0 ? 0x10u : 0x1u);
  // The overlay follows ENGINE_CTRL bit 12 of the head that shows it.
  for (uint32_t h = 0; h < config_.heads; ++h)
    bar0_.update32(nv04::kEngineCtrl + h * nv04::kHeadStride, nv04::engine_ctrl::kVideo, h == f.head ? nv04::engine_ctrl::kVideo : 0u);
  shown_ = b;
  return NvEvoStatus::Ok;
}

void NvEvoPvideo::hide() { bar0_.write32(nv04::pvideo::kStop, 1); }

NvEvoStatus NvEvoNv04Overlay::show(const NvEvoOverlayFrame& f) {
  const bool sizes = f.src_width > 1 && f.src_height > 1 && f.dst_width > 1 && f.dst_height > 1;
  const bool upscale = f.dst_width >= f.src_width && f.dst_height >= f.src_height;
  const int32_t b = f.nv04_brightness;
  const bool csc_ok = b >= -0x3e && b <= 0x69;   // 0x69 - b, 0x3e + b and 0x89 - b all within a byte
  if (config_.nv10() || f.head != 0 || f.planar || !sizes || !upscale || !csc_ok || f.dst_x < 0 || f.dst_y < 0) [[unlikely]]
    return NvEvoStatus::BadArgument;
  using namespace nv04::ov04;
  bar0_.write32(kOeState, 0);
  bar0_.write32(kSuState, 0);
  bar0_.write32(kRmState, 0);
  const uint32_t step_h = ((uint32_t{f.src_height} - 1) << 11) / (uint32_t{f.dst_height} - 1);
  const uint32_t step_w = ((uint32_t{f.src_width} - 1) << 11) / (uint32_t{f.dst_width} - 1);
  bar0_.write32(kStepSize, (step_h & 0xffffu) << 16 | (step_w & 0xffffu));
  bar0_.write32(kControlY, 0x001);
  bar0_.write32(kControlX, 0x111);
  bar0_.write32(kBuff0Start, f.offset);
  bar0_.write32(kBuff1Start, f.offset);
  bar0_.write32(kBuff0Pitch, f.pitch);
  bar0_.write32(kBuff1Pitch, f.pitch);
  bar0_.write32(kBuff0Offset, 0);
  bar0_.write32(kBuff1Offset, 0);
  bar0_.write32(kWindowStart, pack16(f.dst_y, f.dst_x));
  bar0_.write32(kWindowSize, pack16(f.dst_height, f.dst_width));
  bar0_.write32(kFifoThreshold, 0x38);
  bar0_.write32(kFifoBurst, 0x03);
  bar0_.write32(kKey, f.key);
  bar0_.write32(kRedCsc, static_cast<uint32_t>(0x69 - b));
  bar0_.write32(kGreenCsc, static_cast<uint32_t>(0x3e + b));
  bar0_.write32(kBlueCsc, static_cast<uint32_t>(0x89 - b));
  bar0_.write32(kCscAdjust, 0);
  bar0_.write32(kOverlay, kOverlayEnable | (f.color_key ? kOverlayColorKey : 0u) | (f.yuyv ? kOverlayYuyv : 0u));
  bar0_.write32(kSuState, bar0_.read32(kSuState) ^ kSuStateToggle);
  return NvEvoStatus::Ok;
}

void NvEvoNv04Overlay::hide() {
  using namespace nv04::ov04;
  bar0_.update32(kOverlay, kOverlayEnable, 0);
  bar0_.write32(kOeState, 0);
  bar0_.write32(kSuState, 0);
  bar0_.write32(kRmState, 0);
}

}  // namespace hardware::nv_evo
