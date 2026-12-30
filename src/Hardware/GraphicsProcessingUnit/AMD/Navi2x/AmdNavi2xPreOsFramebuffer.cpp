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


#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPreOsFramebuffer.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// The dword index of a display register: its segment base from the discovery table plus its offset.
uint32_t display_word(const Navi2xIdentity& id, const dcn::DisplayReg& reg) { return id.dcn_bases[reg.segment] + reg.offset; }

constexpr uint32_t max3(uint32_t a, uint32_t b, uint32_t c) { return a > b ? (a > c ? a : c) : (b > c ? b : c); }
// The segments the three registers need, all within the three the identity keeps.
constexpr uint32_t kSegmentsNeeded =
    1u + max3(dcn::kD1VgaControl.segment, dcn::kHubp0PriViewportDimension.segment, dcn::kHubpreq0SurfacePitch.segment);
static_assert(kSegmentsNeeded <= 3);

}  // namespace

const char* preos_fb_status_name(PreOsFbStatus status) {
  switch (status) {
    case PreOsFbStatus::kOk: return "ok";
    case PreOsFbStatus::kNoBases: return "no display segment bases";
    case PreOsFbStatus::kRegisterFault: return "display register reads all ones";
  }
  return "?";
}

PreOsFbStatus measure_preos_framebuffer(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, bool virtual_function, uint64_t vram_bytes,
                                        PreOsFbReport* out) {
  *out = PreOsFbReport{};
  const bool has_display = id.display_pipes != 0;
  if (virtual_function || !has_display) return PreOsFbStatus::kOk;   // stolen_vram reserves nothing for either
  if (id.dcn_base_count < kSegmentsNeeded) [[unlikely]] return PreOsFbStatus::kNoBases;

  const uint32_t vga = mmio.read(display_word(id, dcn::kD1VgaControl));
  if (vga == kAllOnes) [[unlikely]] return PreOsFbStatus::kRegisterFault;
  out->measured = true;
  out->vga_mode = dcn::kD1VgaControl.take(vga) != 0;
  if (out->vga_mode) {
    out->scanout_bytes = kVgaAllocationBytes;
  } else {
    const uint32_t viewport = mmio.read(display_word(id, dcn::kHubp0PriViewportDimension));
    const uint32_t pitch = mmio.read(display_word(id, dcn::kHubpreq0SurfacePitch));
    if (viewport == kAllOnes || pitch == kAllOnes) [[unlikely]] {
      out->measured = false;
      return PreOsFbStatus::kRegisterFault;
    }
    out->viewport_height = dcn::kHubp0PriViewportDimension.take(viewport);
    out->pitch = dcn::kHubpreq0SurfacePitch.take(pitch);
    // 14-bit fields: at most 0x3FFF x 0x3FFF x 4, far below 2^64.
    out->scanout_bytes = uint64_t{out->viewport_height} * out->pitch * 4u;
  }
  amd_core::StolenVramInput in;
  in.virtual_function = false;
  in.has_display = true;
  in.scanout_bytes = out->scanout_bytes;
  in.vram_bytes = vram_bytes;
  in.keep_9mib = false;   // GC 10.3 is none of the parts of step 4 that keep 9 MiB
  out->stolen = amd_core::stolen_vram(in);
  return PreOsFbStatus::kOk;
}

}  // namespace hardware::amd_navi2x
