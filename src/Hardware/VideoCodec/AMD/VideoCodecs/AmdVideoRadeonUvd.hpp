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

// The `radeon` driver's UVD 1.0 and 2.2 (R600 to Southern Islands; docs/Hardware/AMD/VideoCodecs.Sequences.md section 8): the VCPU
// windows of the two resume variants, the chip identifiers of UVD 2.2, the common start (uvd_v1_0_start) and stop, the semaphore
// set-up the ring carries after start, the fence and semaphore packets of both versions, the boot clocks and the R6xx memory-controller
// quirks after a successful init.
//
// The registers are the SI header's (uvd31) where the byte addresses of r600d.h agree with it (every register of section 8 except the
// ones below, which the .cpp checks with static_asserts), plus the rv770d.h window set (UVD 2.2), UVD_VCPU_CHIP_ID, UVD_RB_ARB_CTRL and
// the semaphore address registers, which uvd31 does not name. CIK's UVD 4.2 is not here: AmdVideoUvd brings it up as amdgpu does.
//
// Order of use: the family unit sets VCLK/DCLK to radeon_uvd_boot_clocks() (AmdVideoRadeonClocks), allocates the VCPU buffer with
// radeon_uvd_layout(), copies the firmware (UVD 1.0: 128 bytes into the buffer; 2.2: at its start) and the ring, then calls
// resume() and start(), submits radeon_uvd_init_packets() on the ring, applies radeon_uvd_chip_quirks(), and sets the clocks to 0.
// Not thread-safe: one object per engine, driven by one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_video {

// The chips `radeon` runs UVD on before CIK, in the driver's family order (which the "before RV740" rule of the boot clocks uses).
enum class RadeonUvdChip : uint8_t {
  R600, RV610, RV630, RV670, RV620, RV635, RS780, RS880, RV770, RV730, RV710, RV740,
  Cedar, Redwood, Juniper, Cypress, Hemlock, Palm, Sumo, Sumo2, Barts, Turks, Caicos, Cayman, Aruba,
  Tahiti, Pitcairn, Verde, Oland, Hainan,
  Count,
};
const char* radeon_uvd_chip_name(RadeonUvdChip chip);

enum class RadeonUvdResume : uint8_t { None, Uvd10, Uvd22 };
// UVD 1.0: R600-class (R600 to RS880) and RV770; UVD 2.2: RV710/RV730/RV740, Evergreen, Northern Islands, Southern Islands. None for a
// chip without UVD (Hainan) or outside the enum.
RadeonUvdResume radeon_uvd_resume(RadeonUvdChip chip);
// UVD_VCPU_CHIP_ID of a UVD 2.2 chip; false for the others (radeon's resume fails there).
[[nodiscard]] bool radeon_uvd_chip_id(RadeonUvdChip chip, uint32_t* id);

// Byte addresses r600d.h / rv770d.h give that the uvd31 header has no name for.
namespace radeon_uvd_reg {
inline constexpr reg::Reg kSemaAddrLow{0xEF00 / 4, 0, false}, kSemaAddrHigh{0xEF04 / 4, 0, false}, kSemaCmd{0xEF08 / 4, 0, false};
inline constexpr reg::Reg kRbArbCtrl{0xF480 / 4, 0, false};
inline constexpr reg::Reg kVcpuChipId{0xF4D4 / 4, 0, false};
// The rv770d.h window set (offset and size interleaved, as in the SI set at 0xF608).
inline constexpr reg::Reg kCacheOffset0{0xF4D8 / 4, 0, false}, kCacheSize0{0xF4DC / 4, 0, false}, kCacheOffset1{0xF4E0 / 4, 0, false},
                          kCacheSize1{0xF4E4 / 4, 0, false}, kCacheOffset2{0xF4E8 / 4, 0, false}, kCacheSize2{0xF4EC / 4, 0, false};
// R6xx memory controller registers the init quirk writes.
inline constexpr reg::Reg kMcConfig{0x2000 / 4, 0, false}, kRsDqRdRetConf{0x2348 / 4, 0, false};
inline constexpr uint32_t kRbArbCtrlStall = 1u << 3;   // UVD_RB_ARB_CTRL bit 3
}  // namespace radeon_uvd_reg

inline constexpr uint32_t kRadeonUvdDefaultHandles = 10, kRadeonUvdMaxHandles = 30;
inline constexpr uint32_t kRadeonUvdHeapBytes = 256u * 1024u, kRadeonUvdStackBytes = 200u * 1024u, kRadeonUvdSessionBytes = 50u * 1024u;
inline constexpr uint32_t kRadeonUvd10FirmwareOffset = 128;   // UVD 1.0: the firmware starts 128 bytes into the buffer

// The three VCPU windows in 8-byte units, as resume() writes them, and what the buffer must hold.
struct RadeonUvdLayout {
  RadeonUvdResume resume = RadeonUvdResume::None;
  uint32_t offset[3] = {}, size[3] = {};
  uint64_t buffer_bytes = 0;      // from the buffer start to the end of window 2
};
// False: no UVD on the chip, a firmware size of 0, 0 or more than kRadeonUvdMaxHandles
// handles, a buffer address that is not 8-byte aligned, lies past 40 bits or crosses a 256 MB boundary (UVD_LMI_ADDR_EXT holds one nibble
// of bits 31:28 for the whole buffer).
[[nodiscard]] bool radeon_uvd_layout(RadeonUvdChip chip, uint32_t firmware_bytes, uint32_t handles, uint64_t buffer, RadeonUvdLayout* out);

struct AmdVideoRadeonUvdConfig {
  RadeonUvdChip chip = RadeonUvdChip::Count;
  uint64_t buffer = 0;            // MC address of the VCPU buffer
  RadeonUvdLayout layout;         // radeon_uvd_layout(chip, firmware size, handles, buffer)
  uint32_t firmware_first_dword = 0;   // UVD 1.0: the first dword of the loaded firmware, for UVD_FW_START
  uint64_t ring = 0;              // MC address of the ring (40 bits) and its size (power of two, ring_order())
  uint32_t ring_bytes = 0;
};

class AmdVideoRadeonUvd {
 public:
  AmdVideoRadeonUvd(AmdVideoRegisters& regs, AmdVideoPlatform& platform, driver::ITimeSource& time)
      : regs_(regs), platform_(platform), time_(time) {}

  [[nodiscard]] EngineStatus check(const AmdVideoRadeonUvdConfig& config) const;
  // The windows, UVD_LMI_ADDR_EXT, UVD_LMI_EXT40_ADDR and UVD_FW_START (1.0) or UVD_VCPU_CHIP_ID (2.2).
  [[nodiscard]] EngineStatus resume(const AmdVideoRadeonUvdConfig& config);
  // The 13 steps of uvd_v1_0_start; on a boot timeout the VCPU is left in reset with its clock off.
  [[nodiscard]] EngineStatus start(const AmdVideoRadeonUvdConfig& config);
  [[nodiscard]] EngineStatus stop();

 private:
  [[nodiscard]] EngineStatus finish();
  AmdVideoRegisters& regs_;
  AmdVideoPlatform& platform_;
  driver::ITimeSource& time_;
};

// After start: the three semaphore timeout controls = 0xFFFFF, UVD_SEMA_TIMEOUT_STATUS = 8, UVD_SEMA_CNTL = 3 as PACKET0 pairs.
[[nodiscard]] bool radeon_uvd_init_packets(DwordWriter& w);
// The fence: UVD 1.0 {DATA0 = address low, DATA1 = sequence, CMD = 0}; UVD 2.2 {CONTEXT_ID = sequence, DATA0 = address low, DATA1 =
// address bits 39:32, CMD = 0}; then the trap {DATA0 = 0, DATA1 = 0, CMD = 2}. False for a resume of None or an address past 40 bits.
[[nodiscard]] bool radeon_uvd_fence_packets(DwordWriter& w, RadeonUvdResume resume, uint64_t address, uint32_t sequence);
// UVD 2.2 semaphores: SEMA_ADDR_LOW = (addr >> 3) & 0xFFFFF, SEMA_ADDR_HIGH = (addr >> 23) & 0xFFFFF, SEMA_CMD = 1 wait / 0 signal. False
// on UVD 1.0 (radeon has no UVD 1.0 semaphores), an address that is not 8-byte aligned or past 43 bits.
[[nodiscard]] bool radeon_uvd_semaphore_packets(DwordWriter& w, RadeonUvdResume resume, uint64_t address, bool wait);

// VCLK and DCLK in 10 kHz units during init: 10000/10000 before RV740 in radeon's family order, 53300/40000 from it on (0 after).
struct RadeonUvdClocks {
  uint32_t vclk = 0, dclk = 0;
};
RadeonUvdClocks radeon_uvd_boot_clocks(RadeonUvdChip chip);

// After a successful init: RV610/RV630/RV620 write MC_CONFIG = 0, = 1 << 4, RS_DQ_RD_RET_CONF = 0x3F, MC_CONFIG = 0x1F; those and
// RV670/RV635 then set UVD_VCPU_CNTL bit 4. Nothing for the other chips. RegisterFault when a register lies outside the space.
[[nodiscard]] EngineStatus radeon_uvd_chip_quirks(AmdVideoRegisters& regs, RadeonUvdChip chip);

}  // namespace hardware::amd_video
