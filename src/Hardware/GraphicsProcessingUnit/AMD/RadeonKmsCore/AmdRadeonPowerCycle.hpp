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

// Suspend, resume and GPU reset (docs/Hardware/AMD/RadeonKmsCore.md 7.5, the video rules of VideoCodecs.Legacy.md 1.10 and 2.1) and
// the PCI-configuration reset (sections 4 and 15.4): the order of every step, the fence drain with forced completion, the BIOS scratch
// registers kept across, the hibernation freeze of discrete Evergreen and later chips, the ring backup from the saved "next read
// pointer" to the write pointer and its replay after the reset, the forced completion where nothing can be replayed, and the second
// reset without replay when the IB tests fail.
//
// The steps that belong to other parts of the driver (display, buffer manager, power management, the family's ASIC code, PCI power
// states) are IAmdRadeonPowerHooks; this file owns the order, the rings, the fences and the scratch registers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVceCs.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

namespace power_cycle {
inline constexpr uint32_t kPciResetOffset = 0x7c;
inline constexpr uint32_t kPciResetValue = 0x39d5e86b;
inline constexpr uint64_t kDrainTimeoutUs = 10'000'000;   // per ring: the lockup timeout
inline constexpr uint64_t kLegacyCursorLimit = 128ull << 20;
inline constexpr uint32_t kMaxResetTries = 2;              // the second one without replay
}  // namespace power_cycle

class IAmdRadeonPowerHooks {
 public:
  // Suspend step 1.
  virtual void displays_off() = 0;
  virtual void unpin_scanout() = 0;
  [[nodiscard]] virtual bool evict_vram() = 0;
  // UVD: every open session closed by a kernel destroy message (VideoCodecs.Legacy 2.1). False: one failed (suspend goes on).
  [[nodiscard]] virtual bool close_uvd_sessions() = 0;
  // Power management stopped (suspend, reset) and restarted (resume, reset).
  virtual void pm_suspend() = 0;
  virtual void pm_resume() = 0;
  // The family: stops rings, interrupts, GART; brings them back; resets the ASIC.
  [[nodiscard]] virtual bool family_suspend() = 0;
  [[nodiscard]] virtual bool family_resume() = 0;
  [[nodiscard]] virtual bool family_reset() = 0;
  [[nodiscard]] virtual bool ib_tests() = 0;
  virtual void hpd_disable() = 0;
  virtual void hpd_enable() = 0;
  virtual void agp_suspend() = 0;
  [[nodiscard]] virtual bool agp_resume() = 0;
  [[nodiscard]] virtual bool evict_pinned() = 0;
  // PCI: state saved and restored, D3hot and D0.
  virtual void pci_save_state() = 0;
  virtual void pci_restore_state() = 0;
  virtual void pci_d3hot() = 0;
  virtual void pci_d0() = 0;
  // Resume: the cursors pinned again (below `limit` bytes of VRAM, 0: anywhere), ATOM encoder init, the DCE4+ display PLL, the backlight,
  // the previous modes.
  [[nodiscard]] virtual bool pin_cursors(uint64_t limit) = 0;
  virtual void encoder_init() = 0;
  virtual void display_pll_init() = 0;
  virtual void backlight_restore() = 0;
  virtual void restore_modes() = 0;
  // Reset step 2: the ring's saved "next read pointer" (write-back page or the ring's scratch register). False: the ring has none.
  [[nodiscard]] virtual bool next_rptr(RingIndex ring, uint32_t* out) = 0;

 protected:
  IAmdRadeonPowerHooks() = default;
  ~IAmdRadeonPowerHooks() = default;
};

// The PCI configuration space of the device.
class IAmdRadeonPciConfig {
 public:
  [[nodiscard]] virtual bool config_write32(uint32_t offset, uint32_t value) = 0;

 protected:
  IAmdRadeonPciConfig() = default;
  ~IAmdRadeonPciConfig() = default;
};
// 15.4: the PCI-config ASIC reset (0x39d5e86b to offset 0x7c), Southern and Sea Islands only. False elsewhere or if the write failed.
[[nodiscard]] bool pci_config_reset(const AmdRadeonChip& chip, IAmdRadeonPciConfig& config);

// One ring the cycle drains and backs up. `backup`: room for the ring's words (its size; less means a ring that needs more is not
// replayed).
struct PowerRing {
  RingIndex index = RingIndex::Gfx;
  AmdRadeonRing* ring = nullptr;
  AmdRadeonFenceRing* fences = nullptr;
  ArrayView<uint32_t> backup;
};

// Copies the commands from `rptr` up to the write pointer into `out`; returns how many (0: nothing, or more than fit).
uint32_t ring_backup(const AmdRadeonRing& ring, uint32_t rptr, ArrayView<uint32_t> out);
// Writes `words` into the ring and commits them. False when they do not fit.
[[nodiscard]] bool ring_replay(AmdRadeonRing& ring, ArrayView<const uint32_t> words);

enum class PowerStatus : uint8_t {
  Ok,
  VideoBusy,       // VCE handles open: suspend refused (-EINVAL), nothing done
  EvictFailed,
  SuspendFailed,   // the family suspend
  ResumeFailed,    // the family resume (fences forced complete)
  ResetFailed,     // the family reset (fences forced complete)
  IbTestFailed,    // the IB tests failed (after the second reset, for a reset)
  AgpFailed,
  CursorFailed,
  NotSuspended,
};
const char* power_status_name(PowerStatus status);

enum class SuspendKind : uint8_t { Suspend, Freeze };

struct PowerReport {
  uint32_t forced_rings = 0;     // bit per RingIndex: fences forced complete (drain timed out, or nothing to replay)
  uint32_t replayed_rings = 0;   // bit per RingIndex: commands replayed after a reset
  uint32_t resets = 0;           // family resets run
  bool asic_reset_freeze = false;// the hibernation freeze reset the chip and left it on
  bool uvd_close_failed = false;
  bool ib_tests_failed = false;
};

struct PowerCycleConfig {
  AmdRadeonRegisterAccess* access = nullptr;       // for the BIOS scratch registers
  IAmdRadeonPowerHooks* hooks = nullptr;
  ArrayView<PowerRing> rings;
  const AmdRadeonVceSessions* vce_sessions = nullptr;   // null: no VCE
  bool atom_bios = false;                          // the board has an ATOM BIOS (encoder init on resume)
};

class AmdRadeonPowerCycle {
 public:
  explicit AmdRadeonPowerCycle(const PowerCycleConfig& config) : config_(config) {}
  AmdRadeonPowerCycle(const AmdRadeonPowerCycle&) = delete;
  AmdRadeonPowerCycle& operator=(const AmdRadeonPowerCycle&) = delete;

  // 7.5 suspend, steps 1 to 4. A failure after step 1 leaves the device suspended as far as it got (and reports it).
  [[nodiscard]] PowerStatus suspend(SuspendKind kind, PowerReport* report);
  // 7.5 resume. IB test failures are reported in the report and do not stop the resume.
  [[nodiscard]] PowerStatus resume(PowerReport* report);
  // 7.5 GPU reset after a lockup: backup, reset, resume, replay; once more without replay when the IB tests fail.
  [[nodiscard]] PowerStatus gpu_reset(PowerReport* report);
  bool suspended() const;

 private:
  void drain(PowerReport* report);
  void force_all(PowerReport* report);
  [[nodiscard]] PowerStatus reset_and_resume(bool replay, const uint32_t (&saved)[kRingCount], PowerReport* report, bool* replayed);

  PowerCycleConfig config_;
  mutable kernel::Mutex lock_;   // one cycle at a time: a second caller waits
  bool suspended_ = false;
  uint32_t scratch_[AmdRadeonBios::kScratchCount] = {};
};

}  // namespace hardware::amd_radeon
