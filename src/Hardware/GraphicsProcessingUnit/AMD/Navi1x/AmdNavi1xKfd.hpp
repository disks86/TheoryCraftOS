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

#pragma once

// Navi1x.md 17.1, the compute (KFD) side a Navi 1x kernel supplies: the device values of the 17.1 table, the CWSR sizes of a user compute
// queue (through amd_core's kfd_node_sizes, AmdgpuCore.md 17.2.4), the trap-handler buffers and their per-VMID registers, and the five
// debugger sequences of GC 10.1 (stall, trap enable/disable, exception override, wave launch mode, watch points).

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// --- the 17.1 table ---------------------------------------------------------------------------------------------------------------------
struct KfdDeviceInfo {
  uint32_t gfx_target_version = 0;   // 100100 .. 100103
  bool needs_pci_atomics = true;     // false with MEC firmware >= 145 (the firmware emulates them)
  bool compute_on_vf = false;        // Navi 12 only
  uint32_t doorbell_bytes = 8;
  uint32_t watch_points = 4;
  uint32_t eop_bytes = 4096;         // end-of-pipe buffer per queue
};
inline constexpr uint32_t kKfdNoAtomicMecVersion = 145;
inline constexpr uint32_t kKfdWatchPoints = 4;
KfdDeviceInfo kfd_device_info(Chip chip, uint32_t mec_firmware_version);

// The CWSR sizes of 17.1 for a device with `active_cus` compute units after harvest (steps 1-4), with `page_bytes` CPU pages. Empty for no
// compute units or a page size that is not a power of two.
[[nodiscard]] Optional<amd_core::KfdNodeSizes> kfd_queue_sizes(Chip chip, uint32_t active_cus, uint32_t page_bytes = 4096);

// --- trap handler buffers (17.1) --------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kTrapBufferBytes = 8192;        // two GPU pages per process and device, in GTT
inline constexpr uint32_t kTmaOffset = 4096 + 2048;       // TMA = TBA + 4096 + 2048
constexpr uint64_t trap_tma(uint64_t tba) { return tba + kTmaOffset; }
// The SQ_SHADER_TBA/TMA registers (GC segment 0 words 0x10BC-0x10BF), banked by the VMID of GRBM_GFX_CNTL (6.3).
inline constexpr uint32_t kSqShaderTbaLo = 4 * (reg::gc::kSegmentBases[0] + 0x10BC);
inline constexpr uint32_t kSqShaderTbaHi = 4 * (reg::gc::kSegmentBases[0] + 0x10BD);
inline constexpr uint32_t kSqShaderTmaLo = 4 * (reg::gc::kSegmentBases[0] + 0x10BE);
inline constexpr uint32_t kSqShaderTmaHi = 4 * (reg::gc::kSegmentBases[0] + 0x10BF);
inline constexpr uint32_t kSqShaderTbaHiTrapEn = 1u << 31;
// Writes TBA >> 8, TBA >> 40 with TRAP_EN, TMA >> 8 and TMA >> 40 into the registers of `vmid` (1-15). Refused (nothing written) for VMID 0
// or above 15 and a TBA that is not 4 KiB aligned or whose buffers do not fit the 48-bit address space.
[[nodiscard]] bool program_trap_handler(AmdNavi1xGc& gc, uint32_t vmid, uint64_t tba);

// --- debugger registers (17.1, GC segment 0 words) --------------------------------------------------------------------------------------
namespace dbg {
constexpr uint32_t gc_word(uint32_t word) { return 4 * (reg::gc::kSegmentBases[0] + word); }
inline constexpr uint32_t kSpiGdbgWaveCntl = gc_word(0x1F71);    // STALL_RA [0], STALL_VMID [16:1]
inline constexpr uint32_t kSpiGdbgTrapConfig = gc_word(0x1F72);
inline constexpr uint32_t kSpiGdbgTrapMask = gc_word(0x1F73);    // EXCP_EN [8:0], REPLACE [9]
inline constexpr uint32_t kSpiGdbgWaveCntl2 = gc_word(0x1F74);   // VMID_MASK [15:0], MODE [17:16]
inline constexpr uint32_t kSpiGdbgTrapData0 = gc_word(0x1F78), kSpiGdbgTrapData1 = gc_word(0x1F79);
inline constexpr uint32_t kTcpWatch0AddrH = gc_word(0x2040);     // + 3 words per watch point: ADDR_H, ADDR_L, CNTL
inline constexpr uint32_t kSqWatch0AddrH = gc_word(0x10D0);
inline constexpr uint32_t kWatchStrideBytes = 3 * 4;
inline constexpr uint32_t kStallSettleReads = 110;
inline constexpr uint32_t kExcpEnMask = 0x1FFu, kReplaceBit = 1u << 9;
inline constexpr uint32_t kWaveCntl2ModeShift = 16, kWaveCntl2ModeMask = 3u << 16;
// Watch-point CNTL: MASK [22:0] (TCP, mask >> 7) or [23:0] (SQ, mask >> 6), VMID [27:24], MODE [30:29], VALID [31].
inline constexpr uint32_t kWatchVmidShift = 24, kWatchModeShift = 29, kWatchValid = 1u << 31;
inline constexpr uint32_t kTcpMaskBits = 0x7FFFFFu, kSqMaskBits = 0xFFFFFFu;
inline constexpr uint32_t kTcpMaskShift = 7, kSqMaskShift = 6;
// The KFD trap-override modes (AmdgpuCore.Kfd.md) and the one exception GC 10.1 lets a debugger override (KFD_DBG_TRAP_MASK_DBG_ADDRESS_WATCH).
inline constexpr uint32_t kOverrideOr = 0, kOverrideReplace = 1;
inline constexpr uint32_t kAddressWatchException = 0x80;
static_assert(kSpiGdbgTrapConfig == reg::gc::kSpiGdbgTrapConfig && kSpiGdbgTrapMask == reg::gc::kSpiGdbgTrapMask &&
                  kSpiGdbgTrapData0 == reg::gc::kSpiGdbgTrapData0 && kSpiGdbgTrapData1 == reg::gc::kSpiGdbgTrapData1,
              "17.1 words against the generated register table");
}  // namespace dbg

enum class DebugStatus : uint8_t {
  kOk,
  kBadArgument,   // VMID out of range, watch point id above 3, mode out of range, an address above 48 bits
  kUnsupported,   // an override mode other than OR, or an exception other than the address watch (17.1 step 3)
};

// The debugger sequences of 17.1 on GC 10.1. The SPI_GDBG registers are global, so one lock orders the stall/unstall brackets.
class AmdNavi1xDebugger {
 public:
  explicit AmdNavi1xDebugger(AmdNavi1xGc& gc) : gc_(gc) {}
  AmdNavi1xDebugger(const AmdNavi1xDebugger&) = delete;
  AmdNavi1xDebugger& operator=(const AmdNavi1xDebugger&) = delete;

  // Step 1: stall (or resume) the wave launches of `vmid` (0-15).
  [[nodiscard]] DebugStatus stall(uint32_t vmid, bool on);
  // Step 2: enable the debug trap for `vmid`. `restore` (the RLC lost the registers across GFXOFF) rewrites TRAP_CONFIG and the trap data;
  // otherwise TRAP_MASK is cleared.
  [[nodiscard]] DebugStatus enable_trap(uint32_t vmid, bool restore);
  [[nodiscard]] DebugStatus disable_trap(uint32_t vmid);
  // Step 3: EXCP_EN = (requested & request_mask) | (previous & ~request_mask) with REPLACE = mode. `previous` (may be null) gets the old
  // EXCP_EN. Only the OR mode and only the address-watch exception are accepted.
  [[nodiscard]] DebugStatus override_exceptions(uint32_t vmid, uint32_t mode, uint32_t requested, uint32_t request_mask, uint32_t* previous);
  // Step 4: wave launch mode `mode` (0-3) for `vmid`; mode 0 writes the normal mode (VMID_MASK 0, MODE 0).
  [[nodiscard]] DebugStatus set_launch_mode(uint32_t vmid, uint32_t mode);
  // Step 5: watch point `id` (0-3) of `vmid` on `address` (48 bits) with `mask` and `mode` (0-3), in the TCP and SQ copies.
  [[nodiscard]] DebugStatus set_watch(uint32_t id, uint32_t vmid, uint64_t address, uint64_t mask, uint32_t mode);
  [[nodiscard]] DebugStatus clear_watch(uint32_t id);

  static constexpr uint32_t tcp_watch(uint32_t id, uint32_t part) { return dbg::kTcpWatch0AddrH + id * dbg::kWatchStrideBytes + 4 * part; }
  static constexpr uint32_t sq_watch(uint32_t id, uint32_t part) { return dbg::kSqWatch0AddrH + id * dbg::kWatchStrideBytes + 4 * part; }

 private:
  void stall_locked(uint32_t vmid, bool on);

  AmdNavi1xGc& gc_;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_navi1x
