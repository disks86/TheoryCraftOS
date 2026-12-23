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

// Register access through a ring and the KIQ of Navi 1x (docs/Hardware/AMD/Navi1x.md 6.6, 10.4, 10.5, 10.6). The packets are amd_core's
// PM4 writer (GFX10 opcodes); what is Navi 1x's is how they are used:
//
// - a register write is WRITE_DATA with ENGINE_SEL 1 (PFP) and WR_CONFIRM on a graphics ring, WR_CONFIRM alone on a compute ring, and
//   WR_ONE_ADDR alone (no confirm) on the KIQ (10.4);
// - a register read is COPY_DATA into a write-back slot followed by the KIQ fence, then the slot is read (6.6);
// - "write then wait" (the TLB request/acknowledge pair) is one WAIT_REG_MEM with OPERATION 1 only when the CP microcode is new enough
//   (ME 0x46, PFP 0x68, MEC 0x5B, each with feature version 27 or higher); older microcode gets the write and a separate wait (6.6);
// - the KIQ fence is WRITE_DATA of the sequence to memory, and with an interrupt the WRITE_DATA of 0x20000000 to CPC_INT_STATUS that
//   raises source 178 (10.5).
//
// This is why the unit has its own KIQ instead of amd_core::AmdCoreKiq, whose writes always confirm and whose write-then-wait is always the
// combined packet. The fence wait is amd_core's (AmdCoreKiq's limits: 5 ms polled, then 1000 sleeps of 5 ms where sleeping is allowed).
//
// Locking: one kernel::Mutex covers the reservation, the packets and the commit (try_lock when the caller cannot sleep); the fence wait runs
// outside it. Each register read takes its own write-back slot.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi1x {

// The CP microcode versions (the images' ucode and feature versions, section 8).
struct CpFirmware {
  uint32_t me = 0, me_feature = 0;
  uint32_t pfp = 0, pfp_feature = 0;
  uint32_t mec = 0, mec_feature = 0;
};
inline constexpr uint32_t kWriteWaitMe = 0x46, kWriteWaitPfp = 0x68, kWriteWaitMec = 0x5B, kWriteWaitFeature = 27;
// 6.6: whether the write and the wait may be one WAIT_REG_MEM packet.
constexpr bool write_wait_combined(const CpFirmware& fw) {
  return fw.me >= kWriteWaitMe && fw.pfp >= kWriteWaitPfp && fw.mec >= kWriteWaitMec && fw.me_feature >= kWriteWaitFeature &&
         fw.pfp_feature >= kWriteWaitFeature && fw.mec_feature >= kWriteWaitFeature;
}

enum class RingKind : uint8_t { kGfx, kCompute, kKiq };

// 10.4 "Write a register" on a ring of `kind` (register as a dword index).
void emit_register_write(amd_core::AmdCorePm4Writer& writer, RingKind kind, uint32_t reg, uint32_t value);
// 6.6 "write then wait": `reference` is written to `write_reg`, then the CP waits until (`wait_reg` & mask) == reference. The wait runs on
// the PFP of a graphics ring and on the ME elsewhere; poll interval 0x20.
void emit_write_then_wait(amd_core::AmdCorePm4Writer& writer, RingKind kind, const CpFirmware& fw, uint32_t write_reg, uint32_t wait_reg,
                          uint32_t reference, uint32_t mask);
// The words emit_write_then_wait() takes: 7 combined, 5 + 7 separate.
constexpr uint32_t write_then_wait_words(const CpFirmware& fw) { return write_wait_combined(fw) ? 7 : 12; }
inline constexpr uint32_t kWaitInterval = 0x20;

using KiqStatus = amd_core::KiqStatus;

class AmdNavi1xKiq {
 public:
  // `ring` is the KIQ ring (initialized), `fences` the fence sequence on its fence slot. With `interrupt` every fence also raises the
  // generic-2 interrupt (the KIQ's pipe register and CPC_INT_CNTL must have it enabled, AmdNavi1xIh's set_kiq_interrupt()).
  AmdNavi1xKiq(amd_core::AmdCoreRing& ring, amd_core::AmdCoreFences& fences, driver::ITimeSource& time, const CpFirmware& firmware,
               bool interrupt = false)
      : ring_(ring), fences_(fences), time_(time), firmware_(firmware), interrupt_(interrupt) {}
  AmdNavi1xKiq(const AmdNavi1xKiq&) = delete;
  AmdNavi1xKiq& operator=(const AmdNavi1xKiq&) = delete;

  [[nodiscard]] KiqStatus read_register(uint32_t reg, uint32_t* value, bool can_sleep = true);
  [[nodiscard]] KiqStatus write_register(uint32_t reg, uint32_t value, bool can_sleep = true);
  [[nodiscard]] KiqStatus write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, bool can_sleep = true);
  // 10.5. map_queue() takes the real micro engine (graphics 0, compute 1 or 2) and encodes it as GC 10 wants; kBadRequest for another
  // engine (GC 10.1 has no MES) or a micro engine that does not match the engine.
  [[nodiscard]] KiqStatus set_resources(uint64_t queue_mask, uint64_t cleaner_shader_address);
  [[nodiscard]] KiqStatus map_queue(const amd_core::MapQueue& queue);
  [[nodiscard]] KiqStatus unmap_queue(const amd_core::UnmapQueue& queue);
  [[nodiscard]] KiqStatus query_status(uint32_t doorbell_slot, amd_core::KiqEngine engine, uint64_t fence_address, uint64_t fence_value);
  [[nodiscard]] KiqStatus invalidate_tlbs(uint32_t pasid, uint32_t flush_type, bool all_hub, bool can_sleep = true);

  const CpFirmware& firmware() const { return firmware_; }
  static constexpr uint32_t kCpcIntStatusValue = 0x20000000u;

 private:
  template <class Emit>
  [[nodiscard]] KiqStatus run(uint32_t words, bool can_sleep, Emit&& emit);
  [[nodiscard]] KiqStatus wait(uint64_t sequence, bool can_sleep);

  amd_core::AmdCoreRing& ring_;
  amd_core::AmdCoreFences& fences_;
  driver::ITimeSource& time_;
  CpFirmware firmware_;
  bool interrupt_;
  kernel::Mutex lock_;
};

// 10.5 SET_RESOURCES of GC 10 (VMID_MASK 0, QUEUE_TYPE 0, no unmap latency): 8 words; the writer fails on an unaligned cleaner shader.
void emit_set_resources(amd_core::AmdCorePm4Writer& writer, uint64_t queue_mask, uint64_t cleaner_shader_address);

// 10.6 ring test of a graphics, compute or KIQ ring: SCRATCH_REG0 preset to 0xCAFEDEAD by MMIO, SET_UCONFIG_REG of 0xDEADBEEF on the
// ring, then the register polled every microsecond for 100 ms. A ring that fails is marked not ready.
[[nodiscard]] amd_core::RingTestResult ring_test(amd_core::AmdCoreRing& ring, AmdNavi1xGc& gc);

}  // namespace hardware::amd_navi1x
