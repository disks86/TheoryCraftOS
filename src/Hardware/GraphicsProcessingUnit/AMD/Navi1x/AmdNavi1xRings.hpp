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

// Navi1x.md 10.9: the kernel's rings and their priorities, and the cleaner shader. GC 10.1 has one graphics pipe and one kernel graphics
// ring (queue 0 of ME 0 pipe 0, doorbell gfx_ring0, normal priority); kernel compute rings live on ME 1 and are spread over its four pipes
// before a pipe gets a second queue; the first of several compute rings is the high-priority one (pipe priority 2, queue priority 15,
// TUNNEL_DISPATCH: AmdNavi1xMqd's ComputeQueueSetup::high_priority).
//
// The cleaner shader: Navi 10, 14 and 12 run one when ME >= 101, PFP >= 158 and MEC >= 151; its address goes into SET_RESOURCES and a
// job that needs it carries RUN_CLEANER_SHADER after the pipeline sync and before the VM flush. The program itself (62 dwords) is not
// in Navi1x.md, which only names the reference header, so the unit cannot provide it: a caller installs a program it has (the status
// file lists this as an open gap) and, without one, set_resources gets address 0 and no job emits the packet.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kKernelGfxRings = 1;       // GFX10_NUM_GFX_RINGS_NV1X
inline constexpr uint32_t kKernelComputeRings = 8;   // the eight compute-ring doorbells of 4.1
inline constexpr uint32_t kComputePipes = 4;         // pipes of ME 1
inline constexpr uint32_t kMaxQueuePriority = 15;

// Where kernel compute ring `ring` of `rings` lives and whether it is the high-priority one. False for a ring outside 0..rings-1 or more
// rings than doorbells.
struct ComputeRingPlace {
  uint32_t me = 1, pipe = 0, queue = 0;
  uint32_t doorbell = 0;        // 64-bit doorbell number (4.1)
  bool high_priority = false;
};
[[nodiscard]] bool compute_ring_place(uint32_t ring, uint32_t rings, ComputeRingPlace* out);
// SET_RESOURCES' queue mask (10.5) for kernel compute rings 0..rings-1 (one bit MEC * 32 + pipe * 8 + queue each); 0 for a bad count.
uint64_t kernel_queue_mask(uint32_t rings);
// 10.9: the graphics queue's PRIORITY_LEVEL for a requested queue priority (0..15): 1 at the maximum, else 0.
constexpr uint32_t gfx_queue_priority(uint32_t requested) { return requested >= kMaxQueuePriority ? 1 : 0; }

// 10.9: whether the chip and the CP microcode (decimal ucode versions) have the cleaner shader.
inline constexpr uint32_t kCleanerMe = 101, kCleanerPfp = 158, kCleanerMec = 151;
constexpr bool cleaner_shader_supported(Chip chip, const CpFirmware& fw) {
  return chip != Chip::kCyanSkillfish && fw.me >= kCleanerMe && fw.pfp >= kCleanerPfp && fw.mec >= kCleanerMec;
}
inline constexpr uint32_t kCleanerShaderDwords = 62;
inline constexpr uint8_t kRunCleanerShaderOpcode = 0xD2;
inline constexpr uint32_t kRunCleanerShaderWords = 2;
// RUN_CLEANER_SHADER: header (one data word), reserved 0.
void emit_run_cleaner_shader(amd_core::AmdCorePm4Writer& writer);

// The cleaner shader of one device: the program's GPU address once installed (page aligned, video memory), 0 otherwise.
class AmdNavi1xCleanerShader {
 public:
  AmdNavi1xCleanerShader(Chip chip, const CpFirmware& firmware) : supported_(cleaner_shader_supported(chip, firmware)) {}
  bool supported() const { return supported_; }
  // Records the address of a program the caller copied to video memory (`dwords` long, 4 KiB-aligned). False, and nothing installed,
  // when the chip or microcode has no cleaner shader, or for a bad address or an empty program.
  [[nodiscard]] bool install(uint64_t gpu_address, uint32_t dwords);
  bool installed() const { return address_ != 0; }
  // The address for SET_RESOURCES (the KIQ packet takes it >> 8): 0 when nothing is installed.
  uint64_t address() const { return address_; }
  // Whether a job asking for it (process isolation, or the run_cleaner_shader request) gets RUN_CLEANER_SHADER.
  bool emit_for(bool requested) const { return requested && installed(); }

 private:
  bool supported_;
  uint64_t address_ = 0;
};

}  // namespace hardware::amd_navi1x
