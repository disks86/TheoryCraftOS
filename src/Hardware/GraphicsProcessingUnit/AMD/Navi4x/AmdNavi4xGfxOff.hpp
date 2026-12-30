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

// GFXOFF of the graphics core (docs/Hardware/AMD/Navi4x.md 15.2, 18 step 12): the PMFW may power the graphics core off while it is idle
// once the driver allows it (SMU AllowGfxOff, MP1 14.0.2 message 0x28), and must keep it on while the driver touches graphics-core
// registers directly (DisallowGfxOff, 0x29). The RLC is started with SMU_HANDSHAKE_DISABLE only when GFXOFF is not used (7.3.1 step 6).
//
// AmdNavi4xGfxOff counts the reasons the core must stay on. It starts held once (the bring-up's own hold, released by
// release_bring_up() when everything works, step 12); every direct register access takes a GfxOffHold around it. The 0 -> 1 transition
// sends DisallowGfxOff before the access may proceed (a refused message refuses the access: the core may be off), the 1 -> 0 transition
// sends AllowGfxOff (a refused Allow leaves the core on, which is always safe; it is counted). detach() takes the bring-up hold back and
// disallows before the blocks are stopped or suspended, so the teardown may touch the core.
//
// Without an attached SMU (GFXOFF not used: no PMFW, the feature off, or the configuration) every hold succeeds at once: the core never
// powers itself off.
//
// Locking: one kernel::Mutex; the SMU message is sent with it held, so two holders never race a transition. Callers may hold their own
// locks (the TLB lock) around a hold; nothing here calls back into them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi4x {

// The PMFW side: AmdNavi4xSmu, or a test model.
class IGfxOffSmu {
 public:
  // AllowGfxOff (`allow`) or DisallowGfxOff. Ok, or the mailbox's status.
  [[nodiscard]] virtual amd_fw::SmuStatus set_gfxoff(bool allow) = 0;

 protected:
  constexpr IGfxOffSmu() = default;
  ~IGfxOffSmu() = default;
};

enum class GfxOffStatus : uint8_t {
  kOk,
  kRefused,       // the PMFW refused DisallowGfxOff: the core may be powered off, the register access must not happen
  kNotAttached,   // release_bring_up() without attach()
};

class AmdNavi4xGfxOff {
 public:
  AmdNavi4xGfxOff() = default;
  AmdNavi4xGfxOff(const AmdNavi4xGfxOff&) = delete;
  AmdNavi4xGfxOff& operator=(const AmdNavi4xGfxOff&) = delete;

  // GFXOFF is used from now on, with the bring-up's hold taken (the core stays on; nothing is sent: the PMFW starts disallowed).
  void attach(IGfxOffSmu& smu);
  // 18 step 12: the bring-up's hold released; AllowGfxOff when no other hold is taken. kNotAttached without attach() or when it was
  // released already.
  [[nodiscard]] GfxOffStatus release_bring_up();
  // Before stop / suspend: the bring-up's hold taken back (DisallowGfxOff when the core was allowed off), then the SMU forgotten, so the
  // teardown and the next bring-up start with the core on. Holds still taken stay counted and are released normally.
  void detach();

  // A direct graphics-core register access begins: kOk (the core is on until the matching allow()) or kRefused (no hold was taken).
  [[nodiscard]] GfxOffStatus disallow();
  // It ended. The last hold sends AllowGfxOff. A call without a hold is ignored.
  void allow();

  bool attached() const;
  // Whether the core may power off now (attached, no hold, the last AllowGfxOff accepted).
  bool allowed() const;
  uint32_t holds() const;
  struct Counters {
    uint64_t allow_messages = 0, disallow_messages = 0, refused_allows = 0, refused_disallows = 0;
  };
  Counters counters() const;

 private:
  void send_allow_locked();

  mutable kernel::Mutex lock_;
  IGfxOffSmu* smu_ = nullptr;
  uint32_t holds_ = 0;           // the accesses in progress (bring-up hold not included)
  bool bring_up_hold_ = false;   // the bring-up's own hold
  bool allowed_ = false;         // the PMFW accepted AllowGfxOff and no Disallow came since
  Counters counters_;
};

// One direct access: held for the scope (ok() false when the PMFW refused; then nothing must be touched). A null controller always
// succeeds (GFXOFF not used).
class GfxOffHold {
 public:
  explicit GfxOffHold(AmdNavi4xGfxOff* gfxoff) : gfxoff_(gfxoff) {
    if (gfxoff_ && gfxoff_->disallow() != GfxOffStatus::kOk) [[unlikely]] {
      gfxoff_ = nullptr;
      ok_ = false;
    }
  }
  ~GfxOffHold() {
    if (gfxoff_) gfxoff_->allow();
  }
  GfxOffHold(const GfxOffHold&) = delete;
  GfxOffHold& operator=(const GfxOffHold&) = delete;
  bool ok() const { return ok_; }

 private:
  AmdNavi4xGfxOff* gfxoff_;
  bool ok_ = true;
};

}  // namespace hardware::amd_navi4x
