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

// The hardware initialisation of an A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 7 steps 3 to 13, 5.4), run at start, after every resume and after
// every reset: VBIF, RBBM and cache setup, the ring, register protection, the microcode, CP_ME_INIT and the idle wait. Steps 1 and 2 (power and
// OCMEM) are the device's (AdrenoA3xxGpu).
//
// The order is the document's, which differs from the generic order of AdrenoCommandStream's bring_up_cp (ring registers before protection, the
// protection before the microcode); the pieces themselves (RB_CNTL encoding, protect programming, the upload ports, CP_ME_INIT, the idle wait) are that
// unit's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"

namespace hardware::adreno_a3xx {

// RBBM_INT_0 bits (14).
namespace int0 {
inline constexpr uint32_t kGpuIdle = 1u << 0, kAhbError = 1u << 1, kRegTimeout = 1u << 2, kMeMsTimeout = 1u << 3, kPfpMsTimeout = 1u << 4,
                          kAtbBusOverflow = 1u << 5, kVfdError = 1u << 6, kCpSwInt = 1u << 7, kT0PacketInIb = 1u << 8, kOpcodeError = 1u << 9,
                          kReservedBitError = 1u << 10, kHwFault = 1u << 11, kCpDma = 1u << 12, kIb2Int = 1u << 13, kIb1Int = 1u << 14,
                          kRbInt = 1u << 15, kRegProtectFault = 1u << 16, kRbDoneTs = 1u << 17, kVsDoneTs = 1u << 18, kPsDoneTs = 1u << 19,
                          kCacheFlushTs = 1u << 20, kAhbErrorHalt = 1u << 21, kMiscHangDetect = 1u << 24, kUcheOobAccess = 1u << 25;
// What the kernel enables (7 step 4, 14).
inline constexpr uint32_t kEnabled = 0x0231ef22;
static_assert(kEnabled == (kAhbError | kAtbBusOverflow | kT0PacketInIb | kOpcodeError | kReservedBitError | kHwFault | kIb2Int | kIb1Int | kRbInt |
                           kRegProtectFault | kCacheFlushTs | kAhbErrorHalt | kUcheOobAccess));
// The bits this unit treats as fatal for the running job (14: the document's design choice): recovery at once.
inline constexpr uint32_t kFatal = kT0PacketInIb | kOpcodeError | kReservedBitError | kHwFault | kRegProtectFault | kAhbErrorHalt | kUcheOobAccess;
}  // namespace int0

// RBBM_STATUS bit 31 (5.3).
inline constexpr uint32_t kRbbmStatusGpuBusy = 1u << 31;

// 5.4: CP_PROTECT[0..12]; entries 13-15 stay 0.
inline constexpr uint32_t kProtectTable[] = {0x63000040, 0x62000080, 0x600000cc, 0x60000108, 0x64000140, 0x66000400, 0x65000700,
                                             0x610007d8, 0x620007e0, 0x61001178, 0x64001180, 0x60003300, 0x6b00c000};
inline constexpr uint32_t kProtectEntries = sizeof(kProtectTable) / sizeof(kProtectTable[0]);
static_assert(kProtectEntries == 13);
// The ranges those entries protect (first dword register, count): the encoding rule of 5.4 gives the values above (checked by the tests).
struct ProtectRange {
  uint32_t first, count;
};
inline constexpr ProtectRange kProtectRanges[kProtectEntries] = {{0x0010, 8},  {0x0020, 4},   {0x0033, 1},  {0x0042, 1}, {0x0050, 16},
                                                                 {0x0100, 64}, {0x01c0, 32},  {0x01f6, 2},  {0x01f8, 4}, {0x045e, 2},
                                                                 {0x0460, 16}, {0x0cc0, 1},   {0x3000, 2048}};

inline constexpr uint32_t kRingBytes = 32 * 1024;          // 10.1
inline constexpr uint32_t kRbCntlRing32k = 0x0800020c;     // 7 step 6: BUFSZ 12, BLKSZ 2, NO_UPDATE
inline constexpr uint32_t kCpDebugValue = 0x0a000000;      // 7 step 8
inline constexpr uint32_t kCpProtectCtrlValue = 7;         // 7 step 7

// 7 step 3. False for a config that matches no chip row (nothing is written).
[[nodiscard]] bool program_vbif(driver::IRegisterSpace& registers, const ChipConfig& chip);
// 7 step 4. `gmem_ocmem_offset`: the offset of GMEM in OCMEM, when GMEM is there (A330, A305B); written as offset >> 14.
void program_rbbm(driver::IRegisterSpace& registers, const ChipConfig& chip, Optional<uint32_t> gmem_ocmem_offset);

// RBBM_STATUS.GPU_BUSY as the idle wait's busy test (6).
class AdrenoA3xxIdleTest final : public adreno_cs::ICpIdleTest {
 public:
  explicit AdrenoA3xxIdleTest(driver::IRegisterSpace& registers) : registers_(registers) {}
  bool idle() override;

 private:
  driver::IRegisterSpace& registers_;
};

enum class InitError : uint8_t {
  None,
  Chip,         // no VBIF row for the chip
  Ring,         // the ring is not 32 KB, not attached, or above 4 GiB
  Protect,
  Firmware,     // an image missing or empty
  OutOfMemory,
  Stream,       // CP_ME_INIT did not fit the ring (RPTR stuck)
  NotIdle,      // the CP did not go idle after CP_ME_INIT: microcode or setup wrong
};
const char* init_error_name(InitError error);

struct InitParams {
  ChipConfig chip;
  Optional<uint32_t> gmem_ocmem_offset;
  adreno_cs::Ring* ring = nullptr;
  adreno_cs::Memptrs* memptrs = nullptr;
  const adreno_cs::FirmwareImage* pm4 = nullptr;
  const adreno_cs::FirmwareImage* pfp = nullptr;
  uint32_t last_fence_issued = 0;   // the fence clamp of step 5 and 15.4
};

// Steps 3 to 13. A failure after the ME was released halts it again (CP_ME_CNTL = HALT) before returning.
[[nodiscard]] InitError initialize_hardware(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const InitParams& params,
                                            driver::ITimeSource& time);

}  // namespace hardware::adreno_a3xx
