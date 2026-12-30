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

// The memory controller of docs/Hardware/AMD/EvergreenNorthernIslands.md: VRAM sizing (9.1), the waits of 6.3 (MC idle, vertical
// blank, frame), stopping and resuming the display memory clients (12.4, `mc_stop` / `mc_resume`) and the aperture programming
// (9.2, `mc_program`). The address layout (where VRAM and the GTT sit in MC space) is RadeonKmsCore's; this file only programs it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"

namespace hardware::amd_evergreen {

// 9.1.
struct VramInfo {
  uint32_t channel_bits = 0;   // 16, 32 or 64
  uint32_t channels = 0;       // 1, 2, 4 or 8
  uint32_t bus_width = 0;      // channels x channel width
  uint64_t vram_bytes = 0;     // CONFIG_MEMSIZE (MiB, or bytes on Palm/Sumo/Sumo2)
  uint64_t vm_fb_offset = 0;   // Aruba: FUS_MC_VM_FB_OFFSET << 22 (where the carve-out is in system memory); 0 otherwise
};
VramInfo read_vram_info(AmdEvergreenHardware& hw);

// 6.3: SRBM_STATUS & 0x1F00 == 0, 1 us polls, usec_timeout. False on a time-out.
[[nodiscard]] bool wait_for_mc_idle(AmdEvergreenHardware& hw);
// 6.3: the vertical blank of CRTC `crtc` (busy loop; gives up when the CRTC is absent, off, or its position stops moving).
void wait_for_vblank(AmdEvergreenHardware& hw, uint32_t crtc);
// 12.4: until the CRTC's frame counter changes, 1 us polls, usec_timeout. False on a time-out.
[[nodiscard]] bool wait_for_frame(AmdEvergreenHardware& hw, uint32_t crtc);
// The register offset of CRTC n (5.1, 12.1): 0, 0xC00, 0x9800, 0xA400, 0xB000, 0xBC00.
uint32_t crtc_offset(uint32_t crtc);

// What mc_stop saved for mc_resume.
struct McSave {
  static constexpr uint32_t kMaxCrtcs = 6;
  uint32_t vga_render_control = 0;
  uint32_t vga_hdp_control = 0;
  bool crtc_enabled[kMaxCrtcs] = {};
  bool mc_idle = false;           // the step-5 wait ended in time
  uint32_t dp_streams_stopped = 0;   // DCE5 DP SST streams turned off in step 3 (bit per DIG)
};
void mc_stop(AmdEvergreenHardware& hw, McSave* save);
void mc_resume(AmdEvergreenHardware& hw, const McSave& save, uint64_t vram_start);

// 9.2: where VRAM and the GTT are in MC space (inclusive ends), the scratch page, and AGP when the bus has it (Evergreen only).
struct McLayout {
  uint64_t vram_start = 0;
  uint64_t vram_end = 0;
  uint64_t gtt_start = 0;
  uint64_t gtt_end = 0;
  uint64_t vram_scratch = 0;
  bool agp = false;
  uint64_t agp_base = 0;
};
// The whole of 9.2. Returns false when the MC did not become idle before the apertures were written (the kernel warns and goes on;
// so does this, the result is for the log).
[[nodiscard]] bool mc_program(AmdEvergreenHardware& hw, const McLayout& layout);

}  // namespace hardware::amd_evergreen
