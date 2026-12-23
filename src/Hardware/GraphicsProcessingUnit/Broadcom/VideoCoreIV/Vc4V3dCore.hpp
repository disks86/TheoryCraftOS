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

// What the CPU does to the V3D register block directly (docs/Hardware/Broadcom/VideoCoreIV.md sections 5, 7, 10.2, 14, 15 and 17): the set-up after
// every power-up and reset, the interrupt enable and disable sequences, the acknowledgement the fast interrupt routine makes, the binner's overflow
// memory, starting a control thread with its cache clears, the stall cache clear, the hang-state dump and the performance counters.
//
// Not synchronized. The device holds its lock around every call except acknowledge(), which the fast interrupt routine makes: it touches only
// INTCTL and INTDIS, which the locked paths write only while the line is detached or the block's interrupts are disabled (enable/disable), and the
// out-of-memory re-arm (INTCTL/INTENA of OUTOMEM), which acknowledge() leaves alone unless OUTOMEM is pending, when it is masked again first.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_v3d {

// The two control threads.
enum class ControlThread : uint8_t { Bin = 0, Render = 1 };

// The SLCACTL values of section 5: every cache before a binning job, the texture caches before a rendering job, the instruction and uniform caches
// on a suspected hang (GFXH-16).
inline constexpr uint32_t kClearAllSliceCaches = reg::kSlcactl_T1cc.mask() | reg::kSlcactl_T0cc.mask() | reg::kSlcactl_Ucc.mask() | reg::kSlcactl_Icc.mask();
inline constexpr uint32_t kClearTextureCaches = reg::kSlcactl_T1cc.mask() | reg::kSlcactl_T0cc.mask();
inline constexpr uint32_t kClearShaderCaches = reg::kSlcactl_Ucc.mask() | reg::kSlcactl_Icc.mask();
static_assert(kClearAllSliceCaches == 0x0f0f0f0f && kClearTextureCaches == 0x0f0f0000 && kClearShaderCaches == 0x00000f0f);

// The interrupts the driver uses (SPILLUSE is never enabled: its meaning is unverified).
inline constexpr uint32_t kHandledInterrupts = reg::kIntOutomem | reg::kIntFldone | reg::kIntFrdone;

// The registers Linux records for a hang (section 15 step 4, the GET_HANG_STATE layout of section 17), in that order.
struct HangRegisters {
  uint32_t ct0ca = 0, ct0ea = 0, ct1ca = 0, ct1ea = 0, ct0cs = 0, ct1cs = 0, ct0ra0 = 0, ct1ra0 = 0;
  uint32_t bpca = 0, bpcs = 0, bpoa = 0, bpos = 0, vpmbase = 0;
  uint32_t dbge = 0, fdbgo = 0, fdbgb = 0, fdbgr = 0, fdbgs = 0, errstat = 0;
};

class Vc4V3dCore {
 public:
  explicit Vc4V3dCore(driver::IRegisterSpace& v3d) : v3d_(v3d) {}
  driver::IRegisterSpace& registers() { return v3d_; }

  // After every power-up and reset (section 7): VPMBASE = 0, all of the VPM to the graphics pipeline.
  void set_up_after_power_up();
  // Bind and unbind (section 7): BPOA = 0, BPOS = 0, so that the binner holds no stale overflow memory.
  void clear_binner_overflow();

  // Section 14. The enabled set is FLDONE | FRDONE, plus OUTOMEM once the binner pool exists: INTCTL = mask (stale causes cleared), INTDIS = ~mask,
  // INTENA = mask.
  static constexpr uint32_t interrupt_mask(bool outomem) { return reg::kIntFldone | reg::kIntFrdone | (outomem ? reg::kIntOutomem : 0u); }
  void enable_interrupts(bool outomem);
  // INTDIS = all, then INTCTL = all.
  void disable_interrupts();
  // "First use" (section 7): INTENA = OUTOMEM, once the pool has been allocated (it also delivers an OUTOMEM that was pending while masked).
  void enable_out_of_memory();

  // The fast routine's part (section 14, handler step 1 and 2): reads INTCTL, writes it back, masks OUTOMEM if it is set (it stays asserted until the
  // binner gets memory), and returns the causes among FLDONE, FRDONE and OUTOMEM. A block that reads all-ones (powered off, gone) is not taken: 0, and
  // `*dead` is set, with nothing written.
  [[nodiscard]] uint32_t acknowledge(bool* dead = nullptr);

  // The out-of-memory worker's last two steps (section 14): BPOA = address, BPOS = bytes, then INTCTL = OUTOMEM, INTENA = OUTOMEM.
  void supply_overflow(uint32_t bus_address, uint32_t bytes);
  uint32_t overflow_address() { return v3d_.read32(reg::kBpoa); }
  // Whether the binner is still out of memory: OUTOMEM stays asserted in INTCTL until BPOA/BPOS give it memory (section 5). The worker asks this
  // before it hands a slot over, because a second run of the fast routine (another cause raised the line before the first supply) reports an OUTOMEM
  // that the first supply has already answered. A block that reads all-ones is not out of memory.
  [[nodiscard]] bool out_of_memory_asserted();

  // Section 10.2 steps 2 to 4: L2CACTL = L2CCLR, SLCACTL as the thread needs (0x0f0f0f0f before binning, 0x0f0f0000 before rendering), CTnCA = start,
  // CTnEA = end (the doorbell). The caller has made its writes visible (dma_clean) and knows the thread is idle (its completion interrupt came).
  void start_thread(ControlThread thread, uint32_t start, uint32_t end);
  uint32_t current_address(ControlThread thread) { return v3d_.read32(reg::ct_ca(static_cast<uint32_t>(thread))); }
  uint32_t end_address(ControlThread thread) { return v3d_.read32(reg::ct_ea(static_cast<uint32_t>(thread))); }
  // GFXH-16 (section 15 step 3): SLCACTL = 0x00000f0f.
  void clear_shader_caches();

  void capture_hang_state(HangRegisters* out);

  // Performance counters (section 17). start: PCTRS(i) = events[i], PCTRC = mask, PCTRE = 0x80000000 | mask. stop: PCTR(i) is added to totals[i],
  // then PCTRE = 0. At most 16 counters; events are below kPerfEvents. start() is false (nothing written) for a set that breaks either or while
  // counters run; stop() is false (nothing written) unless counters run and `totals` has one entry per counter started.
  static constexpr uint32_t kPerfEvents = 30;
  [[nodiscard]] bool start_counters(ArrayView<const uint8_t> events);
  [[nodiscard]] bool stop_counters(ArrayView<uint64_t> totals);

 private:
  driver::IRegisterSpace& v3d_;
  uint32_t counters_ = 0;   // how many counters run (0: none)
};

}  // namespace hardware::vc4_v3d
