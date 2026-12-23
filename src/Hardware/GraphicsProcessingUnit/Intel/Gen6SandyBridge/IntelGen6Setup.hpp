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

// The Sandy Bridge GT set-up of docs/Hardware/Intel/Gen6SandyBridge.md section 7.3, steps 1 to 5, with forcewake held for the whole of
// it:
//
//   1  clock gating: UCGCTL1 |= bits 5, 7 (BLB and CS never gated); UCGCTL2 = bits 12 | 11 (written whole); MCH_SSKPD WM0 must read 12
//   2  render workarounds by MMIO before the first context exists, so that they land in every context image (masked writes, in order)
//   3  context workarounds (INSTPM force ordering, CACHE_MODE_0 operational flush off) by MMIO; emit_context_workarounds() gives the
//      MI_LOAD_REGISTER_IMM form for the first batch of a new context
//   4  bit-6 swizzling (9.6), decided by intel_mem::detect_swizzle (DISP_ARB_CTL bit 13 kept from the firmware or set from the MAD_DIMM
//      comparison); when on, TILECTL bit 0 and ARB_MODE bit 4
//   5  per-process GTT enables (GAC_ECO_BITS, GAB_CTL, GAM_ECOCHK read-modify-write; GFX_MODE bit 9 masked)
//
// verify() reads every register the steps wrote back and names those that do not hold their bits (18 item 7). The engine start (step 6),
// interrupts (7), RPS/RC6 (8) and the default context (9) are other parts.
//
// Masked registers (6.4) are never read-modify-written: only the bits meant to change are written, with their mask bits.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen6 {

// Bits the steps use (section 5, 7.3).
namespace wa {
inline constexpr uint32_t kUcgctl1BlbUnit = 1u << 5, kUcgctl1CsUnit = 1u << 7;
inline constexpr uint32_t kUcgctl2RccUnit = 1u << 11, kUcgctl2RcpbUnit = 1u << 12;
inline constexpr uint32_t kSskpdWm0Mask = 0x3F, kSskpdWm0Expected = 12;
inline constexpr uint16_t kMiModeVsTimerDispatch = 1u << 6, kMiModeAsyncFlipPerfDisable = 1u << 14;
inline constexpr uint16_t kGfxModePpgttEnable = 1u << 9, kGfxModeExplicitTlbInvalidate = 1u << 13;
inline constexpr uint16_t k3dChickenHizMsaaDisable = 1u << 10;
inline constexpr uint16_t k3dChicken3PipelinedAttributeFetchDisable = 1u << 1, k3dChicken3FastClipCullDisable = 1u << 5;
inline constexpr uint32_t kGtModeValue = 0x02800200u;   // mask bits 9 and 7, value bit 9: 16x4 windower hashing
inline constexpr uint16_t kGtModeHash8x4 = 1u << 7, kGtModeHash16x4 = 1u << 9;
inline constexpr uint16_t kCacheMode0RenderFlushEnable = 1u << 0, kCacheMode0LraEviction = 1u << 5;
inline constexpr uint16_t kInstpmForceOrdering = 1u << 7;
inline constexpr uint16_t kArbModeSwizzle = 1u << 4;
inline constexpr uint32_t kTilectlSwizzle = 1u << 0;
inline constexpr uint32_t kGacEcoPpgttEnable = 1u << 13, kGacEcoPpgttCacheWb = 3u << 8;
inline constexpr uint32_t kGabCtlContinueAfterFault = 1u << 8;
inline constexpr uint32_t kGamEcochkSnbBit = 1u << 10, kGamEcochkPpgttCacheWb = 3u << 3;
}  // namespace wa

struct SetupOptions {
  bool keep_firmware_swizzle = false;   // 9.6: a firmware framebuffer is taken over, keep DISP_ARB_CTL's choice
  bool per_process_gtt = true;          // step 5
};

struct SetupReport {
  uint32_t sskpd = 0;                   // MCH_SSKPD as read
  bool memory_latency_ok = false;       // WM0 == 12 (otherwise the firmware programmed the latency wrongly: display watermarks may underrun)
  intel_mem::SwizzleModes swizzle;      // X and Y modes (None, or Bit9_10 / Bit9)
  bool swizzling() const { return swizzle.x != intel_mem::Swizzle::None; }
};

// verify() result: one bit per register that does not hold what the steps wrote.
enum VerifyBit : uint32_t {
  kVerifyUcgctl1 = 1u << 0, kVerifyUcgctl2 = 1u << 1, kVerifyMiMode = 1u << 2, kVerifyGfxMode = 1u << 3, kVerify3dChicken = 1u << 4,
  kVerify3dChicken3 = 1u << 5, kVerifyGtMode = 1u << 6, kVerifyCacheMode0 = 1u << 7, kVerifyInstpm = 1u << 8, kVerifyArbMode = 1u << 9,
  kVerifyTilectl = 1u << 10, kVerifyDispArbCtl = 1u << 11, kVerifyGacEco = 1u << 12, kVerifyGabCtl = 1u << 13, kVerifyGamEcochk = 1u << 14,
};

class IntelGen6Setup {
 public:
  explicit IntelGen6Setup(intel_mem::IntelMemUncore& uncore) : uncore_(uncore) {}

  // Steps 1 to 5 in order, forcewake (the render well) held throughout. NoWake if the well cannot be woken or a write's FIFO wait failed,
  // Dead if the device answers all-ones. A failure stops at the step that failed; what the earlier steps wrote stays (it is harmless
  // and the next attempt writes it again).
  [[nodiscard]] intel_mem::MemStatus apply(const SetupOptions& options, SetupReport* report);

  // The steps one at a time (each takes forcewake for itself as well).
  [[nodiscard]] intel_mem::MemStatus clock_gating(SetupReport* report);
  [[nodiscard]] intel_mem::MemStatus render_workarounds();
  [[nodiscard]] intel_mem::MemStatus context_workarounds();
  [[nodiscard]] intel_mem::MemStatus swizzle(bool keep_firmware, SetupReport* report);
  [[nodiscard]] intel_mem::MemStatus per_process_gtt();

  // 18 item 7: reads every register back. `*mismatches` gets the VerifyBit of each that does not hold its bits. `options` and `report`
  // say what apply() was asked to do (swizzle and PPGTT bits are only checked when they were written).
  [[nodiscard]] intel_mem::MemStatus verify(const SetupOptions& options, const SetupReport& report, uint32_t* mismatches);

 private:
  [[nodiscard]] intel_mem::MemStatus read(uint32_t offset, uint32_t* value);
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus masked_set(uint32_t offset, uint16_t bits) { return write(offset, (uint32_t{bits} << 16) | bits); }
  [[nodiscard]] intel_mem::MemStatus masked_clear(uint32_t offset, uint16_t bits) { return write(offset, uint32_t{bits} << 16); }

  intel_mem::IntelMemUncore& uncore_;
};

// Step 3 as commands for the first batch of a new context (10.4: an MI_NOOP before the register load): MI_NOOP, then one
// MI_LOAD_REGISTER_IMM of RING_INSTPM (masked set of bit 7) and CACHE_MODE_0 (masked clear of bit 0). 6 dwords.
inline constexpr uint32_t kContextWorkaroundDwords = 6;
[[nodiscard]] intel_mem::MemStatus emit_context_workarounds(intel_mem::IntelMemCommandWriter& w);

// 9.6: the CPU-side swizzle of a byte offset within a tiled object (after the tiling arithmetic). Bit9: bit 6 ^= bit 9 (Y tiling);
// Bit9_10: bit 6 ^= bit 9 ^ bit 10 (X tiling). Other modes do not occur on Sandy Bridge and leave the offset unchanged.
constexpr uint64_t swizzle_offset(intel_mem::Swizzle mode, uint64_t offset) {
  const uint64_t bit9 = (offset >> 9) & 1u, bit10 = (offset >> 10) & 1u;
  const uint64_t flip = mode == intel_mem::Swizzle::Bit9 ? bit9 : (mode == intel_mem::Swizzle::Bit9_10 ? (bit9 ^ bit10) : 0u);
  return offset ^ (flip << 6);
}

}  // namespace hardware::intel_gen6
