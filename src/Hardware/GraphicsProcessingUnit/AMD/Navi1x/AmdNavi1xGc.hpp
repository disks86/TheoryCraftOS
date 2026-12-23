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

// The access patterns of the Navi 1x graphics core (docs/Hardware/AMD/Navi1x.md section 6): direct MMIO of the register BAR (6.1), the
// queue select of GRBM_GFX_CNTL (6.3), the instance select of GRBM_GFX_INDEX (6.4), RLC safe mode (6.5), the GRBM CAM check and programming
// (6.7), the RLC-guarded write a Navi 12 virtual function needs (6.8, through amd_core::AmdCoreRlcg), and the GPU clock counter of 15.2.
// The SMN pair of 6.2 is amd_core::AmdCoreMmio's PCIE pair (PCIE_INDEX2/PCIE_DATA2 are the fallback pair 0x0E/0x0F there).
//
// Locking. GRBM_GFX_CNTL, GRBM_GFX_INDEX and RLC_SAFE_MODE are shared state; each has its own kernel::Mutex, held across
// select-access-deselect (or enter-writes-exit). Lock order: safe mode, then instance select, then queue select. The routines take
// callables, so the deselect and the exit cannot be forgotten. The mutexes may sleep: thread context only; the interrupt routine of the
// unit uses direct registers alone.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kGfxIndexBroadcast = 0xE0000000u;   // SE, SA and instance broadcast
inline constexpr int32_t kAll = -1;                            // "all" for a coordinate of select_instance()

// GRBM_GFX_INDEX for (SE, SA, instance); kAll sets the coordinate's broadcast bit (6.4).
constexpr uint32_t gfx_index_value(int32_t se, int32_t sa, int32_t instance) {
  uint32_t value = 0;
  value |= instance == kAll ? 1u << 30 : (static_cast<uint32_t>(instance) & 0xFFu);
  value |= sa == kAll ? 1u << 29 : (static_cast<uint32_t>(sa) & 0xFFu) << 8;
  value |= se == kAll ? 1u << 31 : (static_cast<uint32_t>(se) & 0xFFu) << 16;
  return value;
}
// GRBM_GFX_CNTL for a queue (6.3): PIPEID | MEID << 2 | VMID << 4 | QUEUEID << 8.
constexpr uint32_t gfx_cntl_value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  return (pipe & 3u) | (me & 3u) << 2 | (vmid & 0xFu) << 4 | (queue & 7u) << 8;
}

enum class SafeModeStatus : uint8_t {
  kEntered,     // RLC_SAFE_MODE.CMD acknowledged
  kNotNeeded,   // the RLC is not running or no gating feature is enabled: nothing written
  kTimeout,     // CMD still 1 after 100 ms; the exit command was sent anyway
};

enum class CamStatus : uint8_t {
  kAlreadyActive,   // firmware had programmed the remap; VGT_ESGS_RING_SIZE restored through the alias
  kProgrammed,      // the seven pairs were written
  kSkipped,         // a virtual function: the host owns the CAM
};

class AmdNavi1xGc {
 public:
  // `mmio` is the register BAR. `rlcg` is the RLC-guarded write path of a virtual function (null on bare metal).
  AmdNavi1xGc(amd_core::AmdCoreMmio& mmio, amd_core::AmdCoreRlcg* rlcg = nullptr) : mmio_(mmio), rlcg_(rlcg) {}
  AmdNavi1xGc(const AmdNavi1xGc&) = delete;
  AmdNavi1xGc& operator=(const AmdNavi1xGc&) = delete;

  amd_core::AmdCoreMmio& mmio() const { return mmio_; }
  driver::IRegisterSpace& space() const { return mmio_.space(); }
  driver::ITimeSource& time() const { return mmio_.time(); }
  bool virtual_function() const { return rlcg_ != nullptr; }

  // 6.1: a register by its MMIO byte offset (registers beyond the BAR go through the PCIE pair).
  uint32_t read(uint32_t mmio) { return mmio_.read(mmio / 4); }
  void write(uint32_t mmio, uint32_t value) { mmio_.write(mmio / 4, value); }
  // Read-modify-write of bits `mask` to `value & mask`; returns the old value.
  uint32_t update(uint32_t mmio, uint32_t mask, uint32_t value);
  // A read-modify-write that writes only when the value changes (the "write only on change" rule of 15.4/15.5). Returns the new value.
  uint32_t update_if_changed(uint32_t mmio, uint32_t mask, uint32_t value);
  // 6.8 / 16: a write that a virtual function sends through the RLC-guarded path; direct on bare metal. False when the RLC refused it.
  [[nodiscard]] bool write_guarded(uint32_t mmio, uint32_t value);

  // 6.3: runs `access` with GRBM_GFX_CNTL selecting (me, pipe, queue, vmid), then writes 0.
  template <typename F>
  void with_queue(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid, F&& access) {
    kernel::ScopedMutex guard(queue_lock_);
    write(reg::gc::kGrbmGfxCntl, gfx_cntl_value(me, pipe, queue, vmid));
    access();
    write(reg::gc::kGrbmGfxCntl, 0);
  }
  // 6.4: runs `access(select)`, where `select(se, sa, instance)` writes GRBM_GFX_INDEX, then restores the broadcast value.
  template <typename F>
  void with_instances(F&& access) {
    kernel::ScopedMutex guard(index_lock_);
    auto select = [this](int32_t se, int32_t sa, int32_t instance) { write(reg::gc::kGrbmGfxIndex, gfx_index_value(se, sa, instance)); };
    access(select);
    write(reg::gc::kGrbmGfxIndex, kGfxIndexBroadcast);
  }
  // The raw GRBM_GFX_INDEX under the instance lock, for tables that give the value directly (the SPM tables of 7.4).
  template <typename F>
  void with_gfx_index(F&& access) {
    kernel::ScopedMutex guard(index_lock_);
    access();
  }

  // 6.5: whether any gating feature is on (safe mode is skipped otherwise). Set by the clock-gating code.
  void set_gating_enabled(bool enabled) { gating_enabled_ = enabled; }
  bool gating_enabled() const { return gating_enabled_; }
  // 6.5: runs `writes` in RLC safe mode. The writes run in every case (also on kNotNeeded, and on kTimeout as the reference does, so a
  // slow RLC does not leave the golden settings half applied); the status says how the RLC answered.
  template <typename F>
  [[nodiscard]] SafeModeStatus in_safe_mode(F&& writes) {
    kernel::ScopedMutex guard(safe_mode_lock_);
    const SafeModeStatus status = enter_safe_mode_locked();
    writes();
    if (status != SafeModeStatus::kNotNeeded) exit_safe_mode_locked();
    return status;
  }
  static constexpr uint32_t kSafeModeEnter = 3;   // CMD | MESSAGE 1
  static constexpr uint32_t kSafeModeExit = 1;    // CMD | MESSAGE 0
  static constexpr uint32_t kSafeModeTimeoutUs = 100'000;

  // 6.7: checks the GRBM CAM and programs it if firmware did not.
  [[nodiscard]] CamStatus program_grbm_cam();
  static constexpr uint32_t kCamProbe = 0xDEADBEEFu;

  // 15.2: the 64-bit GPU clock counter (upper 24 bits valid). Cyan Skillfish has the pair at SMUIO segment 1 offsets 0x0105/0x0106.
  uint64_t gpu_clock_counter(bool cyan_skillfish);
  static constexpr uint32_t kCyanSkillfishTscUpper = 4 * (0x16A00 + 0x0105);
  static constexpr uint32_t kCyanSkillfishTscLower = 4 * (0x16A00 + 0x0106);

 private:
  SafeModeStatus enter_safe_mode_locked();
  void exit_safe_mode_locked();

  amd_core::AmdCoreMmio& mmio_;
  amd_core::AmdCoreRlcg* rlcg_;
  bool gating_enabled_ = false;
  kernel::Mutex safe_mode_lock_, index_lock_, queue_lock_, rmw_lock_;
};

// The seven GRBM CAM pairs of 6.7, in order: (user-config alias, real register), MMIO bytes.
struct CamPair {
  uint32_t alias;
  uint32_t real;
};
inline constexpr CamPair kCamPairs[] = {
    {reg::gc::kVgtTfRingSizeUmd, reg::gc::kVgtTfRingSize},
    {reg::gc::kVgtTfMemoryBaseUmd, reg::gc::kVgtTfMemoryBase},
    {reg::gc::kVgtTfMemoryBaseHiUmd, reg::gc::kVgtTfMemoryBaseHi},
    {reg::gc::kVgtHsOffchipParamUmd, reg::gc::kVgtHsOffchipParam},
    {reg::gc::kVgtEsgsRingSizeUmd, reg::gc::kVgtEsgsRingSize},
    {reg::gc::kVgtGsvsRingSizeUmd, reg::gc::kVgtGsvsRingSize},
    {reg::gc::kSpiConfigCntlRemap, reg::gc::kSpiConfigCntl},
};

}  // namespace hardware::amd_navi1x
