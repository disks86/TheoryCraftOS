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

// What a VMware SVGA device is and can do (Svga.md 1, 5.3, 7.1 steps 2-13, 7.3, 7.4): version negotiation, the capability words, the memory sizes and
// object limits, the 3D device capabilities (devcaps), and the decisions that follow from them (which guest memory objects are usable, the shader model,
// the display back end). identify() only reads the device and writes SVGA_REG_ID; nothing is switched on.
//
// One decision differs from Linux: Linux refuses a device that can fix neither the framebuffer pitch nor report topology (7.1 step 8). The unit keeps
// such a device (QEMU's -vga vmware, Svga.md 16) and takes the pitch from SVGA_REG_BYTES_PER_LINE on it; `pitch_lock` says which case it is.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifoMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

// The 3D device capabilities by SVGA3D_DEVCAP_* index. A devcap the device did not report is absent, which is not the same as zero (7.4 step 3).
class VmwSvgaDevcaps {
 public:
  static constexpr uint32_t kCount = reg::kDevcapMax;

  void clear() {
    for (uint32_t& v : values_) v = 0;
    for (uint32_t& p : present_) p = 0;
  }
  void set(uint32_t index, uint32_t value) {
    if (index >= kCount) [[unlikely]] return;   // (indices the unit does not know are ignored, as Mesa does)
    values_[index] = value;
    present_[index / 32] |= 1u << (index % 32);
  }
  bool has(uint32_t index) const { return index < kCount && (present_[index / 32] >> (index % 32) & 1u) != 0; }
  // The value, or 0 when absent.
  uint32_t value(uint32_t index) const { return has(index) ? values_[index] : 0; }
  uint32_t count_present() const {
    uint32_t n = 0;
    for (uint32_t p : present_) n += static_cast<uint32_t>(__builtin_popcount(p));
    return n;
  }

 private:
  uint32_t values_[kCount] = {};
  uint32_t present_[(kCount + 31) / 32] = {};
};

enum class ShaderModel : uint8_t { None, Sm40, Sm41, Sm50 };
enum class DisplayBackend : uint8_t {
  LegacyUnit,      // the VRAM framebuffer (12.2)
  ScreenObjects,   // SVGA_CAP_SCREEN_OBJECT_2 with GMRs (12.3)
  ScreenTargets,   // guest-backed objects (12.4)
};

struct VmwSvgaDeviceInfo {
  Personality personality = Personality::Svga2;
  uint32_t id = 0;                      // the SVGA_ID the device accepted
  uint32_t capabilities = 0;            // SVGA_REG_CAPABILITIES
  uint32_t capabilities2 = 0;           // SVGA_REG_CAP2, 0 without SVGA_CAP_CAP2_REGISTER
  uint32_t fifo_capabilities_early = 0; // FIFO word 4 as published before configuration (SVGA II with EXTENDED_FIFO; 7.1 step 8), else 0

  uint32_t vram_bytes = 0;              // SVGA_REG_VRAM_SIZE
  uint32_t fifo_bytes = 0;              // SVGA_REG_MEM_SIZE (SVGA II)
  uint32_t max_width = 0, max_height = 0;
  uint32_t initial_width = 0, initial_height = 0;   // 7.1 step 4

  uint32_t gmr_max_ids = 0, gmr_max_pages = 0, gmr_max_descriptor_length = 0;
  uint64_t gmr_memory_bytes = 0;        // MEMORY_SIZE - VRAM_SIZE with GMR2, else the 512 MiB Linux assumes

  uint64_t mob_memory_bytes = 0;        // the guest-backed working-set budget (a performance limit, 9.3)
  uint32_t max_primary_bytes = 0;       // the scan-out budget (MAX_PRIMARY_MEM, else VRAM)
  uint32_t mob_max_bytes = 0;           // SVGA_REG_MOB_MAX_SIZE
  uint32_t screen_target_max_width = 0, screen_target_max_height = 0;
  uint32_t max_texture_width = 0, max_texture_height = 0;

  bool pitch_lock = false;              // the pitch can be fixed (SVGA_CAP_PITCHLOCK, or FIFO PITCHLOCK) or topology is reported
  bool gmrs_usable = false;
  bool mobs_usable = false;
  bool command_buffers = false;         // SVGA_CAP_COMMAND_BUFFERS (Linux needs it; CMD_BUFFERS_2 alone is not used)
  bool has_command_path = false;        // 7.1 step 14.3
  ShaderModel shader_model = ShaderModel::None;
  bool gl43 = false;
  DisplayBackend backend = DisplayBackend::LegacyUnit;
  VmwSvgaDevcaps devcaps;               // read through SVGA_REG_DEV_CAP on guest-backed devices; from the FIFO (parse_fifo_caps) otherwise

  bool has(uint32_t capability) const { return (capabilities & capability) != 0; }
  bool has2(uint32_t capability) const { return (capabilities2 & capability) != 0; }
  // Fences can be emitted (10.4): command buffers, CMD_BUFFERS_2 or the FIFO fence capability.
  bool fences(uint32_t fifo_capabilities) const {
    return has(reg::kCapCommandBuffers) || has(reg::kCapCmdBuffers2) || (fifo_capabilities & reg::kFifoCapFence) != 0;
  }
};

enum class IdentifyStatus : uint8_t {
  Ok,
  SpaceTooSmall,   // the register window cannot hold the registers
  NoDevice,        // SVGA_REG_ID reads all-ones: nothing answers
  Refused,         // the device accepted a version the unit does not speak
};
const char* identify_status_name(IdentifyStatus status);

// 7.1 steps 2 to 13. `fifo` is the SVGA II FIFO memory (read only for its capability word here), or null. `dma_usable`: the unit can give the device
// memory (MOBs need it, step 11).
[[nodiscard]] IdentifyStatus identify(VmwSvgaRegisterFile& registers, IVmwSvgaFifoMemory* fifo, bool dma_usable, VmwSvgaDeviceInfo& out);

enum class FifoCapsStatus : uint8_t {
  Ok,
  NoRecord,     // a well-formed chain without a devcaps record
  Malformed,    // a record length of 1, or a record running past the words given
};
// 7.4: the record chain of FIFO words SVGA_FIFO_3D_CAPS .. _LAST (`words`, normally 256 of them). Of the records whose type lies in 0 ..
// SVGA3D_DEVCAP_MAX - 1, the one with the highest type is taken as {index, value} pairs; unknown indices are ignored. On Malformed `out` is left empty.
[[nodiscard]] FifoCapsStatus parse_fifo_caps(ArrayView<const uint32_t> words, VmwSvgaDevcaps& out);

// 7.3: whether 3D can be offered. `fifo_min` and `hardware_version` are the FIFO MIN and the host's 3D hardware version after the FIFO was enabled
// (VmwSvgaFifo::hardware_version(); 0 on SVGA3). Never on the legacy display unit.
bool three_d_available(const VmwSvgaDeviceInfo& info, uint32_t fifo_min, uint32_t hardware_version);

}  // namespace hardware::vmw_svga
