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

// Bring-up of one UVD 7.x instance (Vega 10/12 one instance, Vega 20 two; docs/Hardware/AMD/VideoCodecs.md sections 7.4 and 9.2,
// VideoCodecs.Sequences.md sections 2.1 and 3): DPG off, the cache windows (each window through its own 64-bit BAR so that the firmware
// window can sit at the PSP TMR address), the start with its delays and boot retries, the decode ring and both encode rings, and the stop.
//
// Order of use (7.1, Sequences 3): the family unit powers the block through the SMU, allocates each instance's VCPU buffer (uvd_layout with
// UvdModel::Uvd70 and 40 sessions), copies the firmware (driver load) or has the PSP load it, then calls prepare() on every non-harvested
// instance and boot() on each in turn (start() does both for one instance; instances are separate register sets, so the two orders differ
// only in interleaving). A harvested instance gets no AmdVideoUvd7. The worst case of boot() is about 10.2 s.
//
// The registers are SOC15: the AmdVideoRegisters handed in carries the instance's segment bases from IP discovery.
//
// Not thread-safe: one AmdVideoUvd7 per instance, driven by one thread at a time (the family unit's engine lock).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"

namespace hardware::amd_video {

struct AmdVideoUvd7Config {
  UvdLayout layout;                  // uvd_layout(UvdModel::Uvd70, ucode, 40, vcpu_buffer): the firmware size and the window sizes
  uint64_t vcpu_buffer = 0;          // MC address of this instance's VCPU buffer
  bool psp_load = false;             // the PSP loaded the firmware (ucode id UVD for instance 0, UVD1 for instance 1)
  uint64_t psp_tmr = 0;              // with psp_load: the TMR address of this instance's image
  uint32_t gb_addr_config = 0;       // GB_ADDR_CONFIG, copied to the three UDEC address registers
  uint64_t ring = 0;                 // decode ring: 64-byte aligned, size a power of two (ring_order())
  uint32_t ring_bytes = 0;
  struct EncodeRing {
    uint64_t address = 0;            // 64-byte aligned
    uint32_t bytes = 0;              // a non-zero multiple of 16 bytes, at least 64
    uint32_t wptr = 0;               // the ring's write pointer in dwords (RPTR and WPTR start there)
  } encode[2];                       // UVD 7 always has two encode rings per instance (7.4)
};

// The VCPU addresses windows 1 and 2 start at (Sequences 2.1 steps 4 and 5): OFFSET1 = 1 << 21, OFFSET2 = 2 << 21.
inline constexpr uint32_t kUvd7HeapOffset = 1u << 21, kUvd7StackOffset = 2u << 21;
inline constexpr uint32_t kUvd7Sessions = 40;   // AMDGPU_MAX_UVD_HANDLES: the stack window is sized for 40 sessions on UVD 7

// Where each window's BAR points (9.2, 7.4): the firmware window at the TMR (PSP) or the buffer (offset 256 >> 3); the heap after the
// firmware part (the whole buffer is free of firmware with PSP load); the stack and sessions after the heap.
struct Uvd7Windows {
  uint64_t bar[3] = {};
  uint32_t offset[3] = {}, size[3] = {};
};
[[nodiscard]] bool uvd7_windows(const AmdVideoUvd7Config& config, Uvd7Windows* out);

class AmdVideoUvd7 {
 public:
  AmdVideoUvd7(AmdVideoRegisters& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  // Checks a configuration without touching the engine: the layout (UVD 7, 40 sessions), the buffer large enough for the windows, the
  // decode ring and both encode rings, the TMR address with PSP load.
  [[nodiscard]] EngineStatus check(const AmdVideoUvd7Config& config) const;
  // UVD_POWER_STATUS.UVD_PG_MODE = 0 (DPG off), then mc_resume().
  [[nodiscard]] EngineStatus prepare(const AmdVideoUvd7Config& config);
  // The windows (9.2 for UVD 7): firmware BAR, OFFSET0, SIZE0, heap BAR / OFFSET1 / SIZE1, stack BAR / OFFSET2 / SIZE2, the three UDEC address
  // registers and UVD_GP_SCRATCH4 = 40 sessions.
  [[nodiscard]] EngineStatus mc_resume(const AmdVideoUvd7Config& config);
  // Sequences 3 steps 1 to 12. On a boot timeout the VCPU is left in reset with its clock off, UVD_STATUS 0, and no ring enabled.
  [[nodiscard]] EngineStatus boot(const AmdVideoUvd7Config& config);
  // prepare() then boot().
  [[nodiscard]] EngineStatus start(const AmdVideoUvd7Config& config);
  // Sequences 3 stop: RBC idle, stall, VCPU reset, clock off, unstall. Reports register faults only (the stop has no waits on status).
  [[nodiscard]] EngineStatus stop();

 private:
  void abandon();
  [[nodiscard]] EngineStatus finish();

  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
};

// UVD_LMI_CTRL of UVD 7 (Sequences 2.1 step 11 and 3 step 5): WRITE_CLEAN_TIMER 0x40 | WRITE_CLEAN_TIMER_EN | DATA_COHERENCY_EN |
// VCPU_DATA_COHERENCY_EN | REQ_MODE | bit 20.
inline constexpr uint32_t kUvd7LmiCtrl = 0x00302340u;

}  // namespace hardware::amd_video
