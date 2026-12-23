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

// The display PLL manager of document 12.4 for versions 9-13 and DG2: the PLLs of each platform, which port may use which, sharing of
// identical states, HTI reservations, the enable and disable sequences (Skylake DPLLs, Broxton/Gemini Lake port PLLs, combo and TBT
// PLLs, MG and Dekel Type-C PLLs, DG2 MPLLB), the port clock routing (DPLL_CTRL2, DPCLKA, DDI_CLK_SEL), TRANS_CLK_SEL, and the read-out
// of what the firmware left running. Versions 14+ program their PLL inside the PHY over the message bus (12.6.5, 12.6.6): init()
// refuses them. Raising the voltage for a faster clock is the CD clock code's job and must come first (12.8).
#pragma once

#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

enum class PllKind : uint8_t { SklDpll0, SklDpll, BxtPort, Combo, Tbt, Mg, Dekel, Snps };

enum class [[nodiscard]] PllStatus : uint8_t {
  Ok,
  InvalidArgument,   // a port or transcoder the part does not have, or a PLL index out of range
  Unsupported,       // no state for this clock on this PLL
  NoFreePll,         // every allowed PLL is in use with another state, or reserved by HTI
  Reserved,          // the port's PHY is reserved by HTI
  PowerTimeout,      // PLL_POWER_STATE (or PORT_PLL_POWER_STATE) did not follow
  LockTimeout,       // PLL_LOCK / DPLL_STATUS did not set or clear
  PhyAccessFailed,   // a Dekel window access was refused
  NotAcquired,       // release or route of a port that holds no PLL
  DeviceLost,        // a status register read back as all ones while waiting
};

struct PllDesc {
  PllKind kind = PllKind::Combo;
  uint8_t id = 0;          // hardware number: DPLL id (Skylake), BXT port, DPCLKA select value, tc port (MG/Dekel), PHY (MPLLB)
  uint32_t enable = 0;     // enable/control register (Skylake DPLL0: LCPLL1_CTL)
  uint32_t cfgcr0 = 0;     // Skylake: DPLL_CFGCR1; combo/TBT: CFGCR0
  uint32_t cfgcr1 = 0;     // Skylake: DPLL_CFGCR2; combo/TBT: CFGCR1
};

// One computed PLL state; only the member of `kind` is meaningful.
struct PllHwState {
  PllKind kind = PllKind::Combo;
  PllOutput output = PllOutput::Dp;
  uint32_t port_clock = 0;
  SklDpllState skl;
  BxtPllState bxt;
  ComboPllState combo;
  TcPllState tc;
  pll_tables::SnpsState snps{};
  bool ref_38_4 = false;   // DG2 TC1 in DP-alt mode
  int8_t afc_startup = -1; // VBT AFC start-up override (combo on 12+, Dekel), -1 = none
  bool same_as(const PllHwState& o) const;
};

struct PllRequest {
  uint8_t port = kPortA;
  PllOutput output = PllOutput::Dp;
  uint32_t port_clock = 0;
  bool ssc = false;         // spread spectrum (DP, panel or sink allowing it)
  bool tbt = false;         // Type-C port in Thunderbolt mode: the TBT PLL
  bool dp_alt = false;      // DG2 TC1 in DP-alt mode: 38.4 MHz reference
  int8_t afc_startup = -1;  // VBT AFC start-up value, -1 = none
};

class IntelDisplaySklPll {
 public:
  static constexpr uint32_t kMaxPlls = 12;

  // `dekel` is needed on versions 12-13 (Type-C PLLs); may be null elsewhere.
  IntelDisplaySklPll(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklDekel* dekel)
      : r_(registers), time_(time), info_(info), dekel_(dekel) {
    for (uint8_t& pll : port_pll_) pll = kNoPll;
  }
  static constexpr uint8_t kNoPll = 0xFF;

  // Builds the PLL list of the platform and reads the HTI reservations (version 12+). False for version 14+ and unknown parts, and for
  // version 12-13 without a Dekel accessor.
  [[nodiscard]] bool init();

  uint32_t count() const { return count_; }
  const PllDesc& desc(uint32_t index) const { return plls_[index < count_ ? index : 0]; }
  // PLL index of a kind and hardware id, or -1.
  int find(PllKind kind, uint8_t id) const;
  bool hti_reserved_pll(uint32_t index) const { return index < count_ && (hti_plls_ >> index) & 1u; }
  bool hti_reserved_phy(uint8_t phy) const { return phy < 16 && (hti_phys_ >> phy) & 1u; }

  // The state a request needs on the PLL kind its port uses.
  [[nodiscard]] PllStatus compute(const PllRequest& request, PllHwState* out) const;
  // Picks a PLL for the port (sharing one that already runs the identical state), enables it when it was idle, and records the port as
  // its user. The PLL index goes to `index`.
  [[nodiscard]] PllStatus acquire(const PllRequest& request, const PllHwState& state, uint32_t* index);
  // Drops the port's use; the last user disables the PLL.
  [[nodiscard]] PllStatus release(uint8_t port);
  int pll_of_port(uint8_t port) const { return port < kPortCount && port_pll_[port] != kNoPll ? int(port_pll_[port]) : -1; }
  uint32_t users(uint32_t index) const { return index < count_ ? users_[index] : 0; }

  // Routes the PLL that the port holds to its DDI (DPLL_CTRL2, DPCLKA, DDI_CLK_SEL; nothing on BXT/GLK and DG2), or gates it again.
  [[nodiscard]] PllStatus route(uint8_t port);
  [[nodiscard]] PllStatus unroute(uint8_t port);
  // TRANS_CLK_SEL of a pipe transcoder (A-D) to the port, or to none.
  [[nodiscard]] PllStatus select_transcoder_clock(uint8_t transcoder, uint8_t port);
  [[nodiscard]] PllStatus clear_transcoder_clock(uint8_t transcoder);

  // Enable/disable one PLL with a state (used by acquire/release; exposed for the resume path that restores a saved state).
  [[nodiscard]] PllStatus enable(uint32_t index, const PllHwState& state);
  [[nodiscard]] PllStatus disable(uint32_t index);

  // Reads a PLL's state back from the hardware (12.4 read-out formulas), port_clock included. `enabled` gets the enable bit.
  [[nodiscard]] PllStatus read_out(uint32_t index, PllHwState* out, bool* enabled);
  // 7.2: the PLL the hardware routes to `port` now (the inverse of route()); *index = -1 when the port's clock is gated or not
  // selected. Unsupported on version 14+ (the PLL is the PHY's).
  [[nodiscard]] PllStatus read_routing(uint8_t port, int* index);
  // 7.2: records a running firmware PLL as used by `port` with its read-out state, without touching the hardware, so that the
  // firmware's mode can be kept and released later like any other.
  [[nodiscard]] PllStatus adopt(uint8_t port, uint32_t index, const PllHwState& state);
  // Undoes adopt(): drops the port's use without touching the hardware (the PLL keeps running).
  [[nodiscard]] PllStatus disown(uint8_t port);
  // The link rate the port runs on its PLL (0 when it holds none).
  [[nodiscard]] uint32_t port_clock(uint8_t port) const;

 private:
  [[nodiscard]] bool combo_route_location(uint8_t phy, uint32_t* reg_offset, uint32_t* shift, uint32_t* off) const;
  bool candidate(uint32_t index, const PllRequest& request) const;
  PllStatus enable_locked(uint32_t index, const PllHwState& state);
  PllStatus disable_locked(uint32_t index);
  PllStatus enable_skl(const PllDesc& d, const PllHwState& s);
  PllStatus enable_bxt(const PllDesc& d, const PllHwState& s);
  PllStatus enable_combo(uint32_t index, const PllDesc& d, const PllHwState& s);
  PllStatus enable_snps(const PllDesc& d, const PllHwState& s);
  PllStatus write_tc(const PllDesc& d, const PllHwState& s);
  PllStatus read_tc(const PllDesc& d, TcPllState* s);
  PllStatus route_combo(uint8_t phy, uint8_t select);
  PllStatus wait(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us, PllStatus timeout_status);
  void add(PllKind kind, uint8_t id, uint32_t enable, uint32_t cfgcr0 = 0, uint32_t cfgcr1 = 0);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklDekel* dekel_;
  kernel::Mutex mutex_;   // the PLL use counts and the shared routing registers
  PllDesc plls_[kMaxPlls];
  PllHwState states_[kMaxPlls];
  uint8_t users_[kMaxPlls] = {};
  uint8_t port_pll_[kPortCount];
  uint32_t port_clock_[kPortCount] = {};   // each user's own clock (TBT ports share one PLL at different link rates)
  uint32_t count_ = 0;
  uint32_t hti_plls_ = 0;    // bit per PLL index
  uint32_t hti_phys_ = 0;    // bit per PHY
};

}  // namespace hardware::intel_display_skl
