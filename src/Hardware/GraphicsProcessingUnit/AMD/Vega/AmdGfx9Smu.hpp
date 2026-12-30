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

// The APU SMU messages the GFX9 bring-up needs (docs/Hardware/AMD/Vega.md 7.2 step 5.3, 13.1.2, 15.5; FirmwarePspSmu.md 6.5-6.7 and
// the "Raven run time" list of 7.6). On the Raven family and the Renoir family the SMU firmware is part of the platform BIOS (7.4), so
// the mailbox answers from the probe on; nothing has to be loaded or started first.
//   - Raven, Picasso, Raven2 (MP1 10.0.x): the powerplay mailbox of 6.7 (LegacyMailbox, LegacyKind::Powerplay) with the rv_ppsmc
//     numbers (FirmwarePspSmu.SmuMessages.md);
//   - Renoir, Green Sardine (MP1 12.0.x): the swsmu mailbox of 6.5 with the renoir_ppt map (FirmwarePspSmu.SwsmuMaps.md).
// Both through FirmwarePspSmu's mailbox classes; the mailbox registers come from smu_traits() resolved on the MP1 segment of 4.2.
//
// What it does: the MMHUB power-gating request of 7.2 step 5.3 (Raven, Raven2: PowerGateMmHub), the SDMA power-up / power-down of
// 13.1.2 (ISdmaPowerControl: PowerUpSdma / PowerDownSdma), and the GFXOFF control of 15.5 (IGfxoffControl): a nesting count that
// starts at one (GFXOFF not allowed, as after power-on); the first disallow sends the "disable GFXOFF" message and waits until
// PWR_GFXOFF_STATUS reads 2 (AmdGfx9Gc::wait_gfxoff_exit, D5), the allow that brings the count to zero sends the "enable GFXOFF"
// message, and only when GFXOFF is permitted on this board (gfxoff_used, no 15.5 quirk, and the RLC rule of 8.3 told through
// set_gfxoff_permitted). The void calls of the interfaces record their failure (last_error, failures); a count that would go below
// zero is refused and counted, never wrapped.
//
// Locking: gfxoff_mutex_ covers the GFXOFF count, the permission and the message that changes the state, so a disallow that returns
// has GFXOFF left; mutex_ covers the error record only; the mailboxes have their own lock. Order: gfxoff_mutex_, mutex_, the mailbox.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Sdma.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

// FirmwarePspSmu's name of a GFX9 chip (its firmware and SMU tables are chosen by it, AmdFwIdentify.hpp).
amd_fw::Chip fw_chip(Chip chip);

// The PPSMC numbers of rv_ppsmc.h (FirmwarePspSmu.SmuMessages.md) this class sends on the Raven family.
inline constexpr uint16_t kRvMsgGetSmuVersion = 0x02;
inline constexpr uint16_t kRvMsgEnableGfxOff = 0x07;
inline constexpr uint16_t kRvMsgDisableGfxOff = 0x08;
inline constexpr uint16_t kRvMsgPowerDownVcn = 0x0B;
inline constexpr uint16_t kRvMsgPowerUpVcn = 0x0C;
inline constexpr uint16_t kRvMsgPowerDownSdma = 0x0D;
inline constexpr uint16_t kRvMsgPowerUpSdma = 0x0E;
inline constexpr uint16_t kRvMsgPowerGateMmHub = 0x35;
inline constexpr uint16_t kRvMsgDeviceDriverReset = 0x1E;
// FirmwarePspSmu.md 15.9: the mode-2 reset message carries 2 (the graphics and multimedia blocks only), on both families.
inline constexpr uint32_t kSmuResetMode2 = 2;

enum class ApuSmuStatus : uint8_t {
  kOk,
  kNotApu,          // a discrete chip: its SMU is started after the PSP load (FirmwarePspSmu.md 7.3), not by this class
  kNotSupported,    // the message is not for this chip (MMHUB power gating on Picasso or the Renoir family)
  kNoMailbox,       // smu_traits() or the MP1 segment did not give the mailbox (init failed)
  kSmuFailed,       // the SMU answered with a failure, or did not answer (smu_status() says which)
  kGfxoffNotLeft,   // "disable GFXOFF" was acknowledged but PWR_GFXOFF_STATUS did not reach 2 in time
  kUnbalanced,      // allow_gfxoff without a matching disallow
};
const char* apu_smu_status_name(ApuSmuStatus status);

class AmdGfx9ApuSmu final : public ISdmaPowerControl, public IGfxoffControl {
 public:
  // `device` gives the register BAR and the MP1 segment; `gc` the GFXOFF status poll of 15.5. GFXOFF starts permitted by the board
  // rule of 15.5 (gfxoff_permitted_on); the RLC rule of 8.3 can lower it later (set_gfxoff_permitted).
  AmdGfx9ApuSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, AmdGfx9Gc& gc, const Identity& identity,
                uint64_t polls = amd_fw::kPowerplayPolls);
  AmdGfx9ApuSmu(const AmdGfx9ApuSmu&) = delete;
  AmdGfx9ApuSmu& operator=(const AmdGfx9ApuSmu&) = delete;

  // True on the Raven and Renoir families.
  static bool supported(Chip chip);
  // 15.5: whether this board may use GFXOFF at all (the chip uses it and the board is not in the quirk table).
  static bool gfxoff_permitted_on(const Identity& identity);

  // Resolves the mailbox. kNotApu on a discrete chip, kNoMailbox when it cannot be addressed. Sends nothing.
  [[nodiscard]] ApuSmuStatus init();
  bool ready() const { return legacy_.has_value() || swsmu_.has_value(); }

  // FirmwarePspSmu.md 6.7 / 7.6 step 4: GetSmuVersion (message 0x02 on both families). `raw` gets the value the SMU answered (program
  // 31:24, major 23:16, minor 15:8, debug 7:0); nothing is written on a failure.
  [[nodiscard]] ApuSmuStatus read_smu_version(uint32_t* raw);
  // 7.2 step 5.3 (Raven, Raven2).
  [[nodiscard]] ApuSmuStatus power_gate_mmhub();
  // 13.1.2.
  [[nodiscard]] ApuSmuStatus sdma_power(bool up);
  // 13.2 / VideoCodecs.md 4.4, 7.1 step 4: PowerUpVcn / PowerDownVcn with argument 0 (FirmwarePspSmu.md 7.6 "Raven run time"; the renoir
  // map of FirmwarePspSmu.SwsmuMaps.md on the Renoir family). JPEG 1.0 of the Raven family is powered with VCN.
  [[nodiscard]] ApuSmuStatus vcn_power(bool up);
  // PowerUpJpeg / PowerDownJpeg (argument 0): the Renoir family's JPEG 2.0 only; kNotSupported on the Raven family.
  [[nodiscard]] ApuSmuStatus jpeg_power(bool up);
  // 15.6 / FirmwarePspSmu.md 15.9: the mode-2 reset, DeviceDriverReset (Raven family, 0x1E) or GfxDeviceDriverReset (Renoir family,
  // renoir map) with argument 2, waited for like every other message (the asynchronous form is the 13.0.6 class only).
  [[nodiscard]] ApuSmuStatus mode2_reset();

  // 8.3 / 15.5: GFXOFF may be allowed (the RLC firmware passed gfxoff_rlc_ok). Lowering it while GFXOFF is allowed leaves the SMU as it
  // is until the next allow; set it before the bring-up's first allow.
  void set_gfxoff_permitted(bool permitted);
  bool gfxoff_permitted() const { return gfxoff_permitted_; }
  // The GFXOFF state as this class left it: allowed (the SMU may enter GFXOFF) or not.
  bool gfxoff_allowed();
  uint32_t gfxoff_disallow_count();

  // --- ISdmaPowerControl
  [[nodiscard]] bool power_up_sdma() override { return sdma_power(true) == ApuSmuStatus::kOk; }
  void power_down_sdma() override { (void)sdma_power(false); }
  // --- IGfxoffControl (nesting)
  void disallow_gfxoff() override;
  void allow_gfxoff() override;

  // The last failure of any call (kOk when none failed since init) and how many calls failed.
  ApuSmuStatus last_error();
  amd_fw::SmuStatus smu_status();
  uint32_t failures();

 private:
  enum class Request : uint8_t {
    kEnableGfxoff, kDisableGfxoff, kPowerUpSdma, kPowerDownSdma, kPowerGateMmhub, kGetSmuVersion, kMode2Reset, kPowerUpVcn,
    kPowerDownVcn, kPowerUpJpeg, kPowerDownJpeg,
  };
  [[nodiscard]] ApuSmuStatus send(Request request, uint32_t* result = nullptr, uint32_t argument = 0);
  ApuSmuStatus record(ApuSmuStatus status);

  amd_fw::IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  AmdGfx9Gc& gc_;
  Identity identity_;
  uint64_t polls_;
  Optional<amd_fw::LegacyMailbox> legacy_;
  Optional<amd_fw::SwsmuMailbox> swsmu_;
  kernel::Mutex gfxoff_mutex_;   // the GFXOFF count, permission and state
  kernel::Mutex mutex_;          // the error record
  uint32_t disallow_count_ = 1;
  bool gfxoff_permitted_ = false;
  bool gfxoff_allowed_ = false;
  ApuSmuStatus last_error_ = ApuSmuStatus::kOk;
  amd_fw::SmuStatus smu_status_ = amd_fw::SmuStatus::Ok;
  uint32_t failures_ = 0;
};

// The PPSMC numbers of PrepareMp1ForUnload on the discrete RAS chips (FirmwarePspSmu.SmuMessages.md vega20_ppsmc.h; the arcturus_ppt
// map of FirmwarePspSmu.SwsmuMaps.md gives 0x2C, carried by FirmwarePspSmu's map).
inline constexpr uint16_t kVega20MsgPrepareMp1ForUnload = 0x40;

// The one SMU message the discrete chips need from this unit before their SMU is started (FirmwarePspSmu.md 7.2 step 10, the hook
// IPspLoadHooks::prepare_mp1_for_unload): in a reset with RAS on MP0 11.0.2 (Vega 20) and 11.0.4 (Arcturus) the PSP reloads the SMU
// firmware, and the running PMFW is told first (PrepareMp1ForUnload, no argument). The SMU firmware the PSP loaded at the previous
// start is still running at that point, so its mailbox answers without the driver tables of 7.3 (G-SMUVRAM concerns those tables only).
//   - Vega 20 (MP1 11.0.2, powerplay vega20_smumgr): FirmwarePspSmu's powerplay mailbox (6.7) with message 0x40;
//   - Arcturus (MP1 11.0.2, swsmu arcturus_ppt): the swsmu mailbox (6.5) with the arcturus map.
// Any other chip is refused with kNotSupported (the loader never asks there). The mailbox has its own lock.
class AmdGfx9DgpuSmu {
 public:
  // `polls` 0: the family's own count (powerplay 1 000 000, swsmu 2 000 000 polls of 1 us, FirmwarePspSmu.md 6.1).
  AmdGfx9DgpuSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, Chip chip, uint64_t polls = 0);
  AmdGfx9DgpuSmu(const AmdGfx9DgpuSmu&) = delete;
  AmdGfx9DgpuSmu& operator=(const AmdGfx9DgpuSmu&) = delete;

  // Vega 20 and Arcturus.
  static bool supported(Chip chip) { return chip == Chip::kVega20 || chip == Chip::kArcturus; }
  // Resolves the mailbox (kNotSupported on another chip, kNoMailbox when it cannot be addressed). Sends nothing.
  [[nodiscard]] ApuSmuStatus init();
  bool ready() const { return legacy_.has_value() || swsmu_.has_value(); }
  // PrepareMp1ForUnload, waited for. kSmuFailed when the SMU refused or did not answer (smu_status() says which).
  [[nodiscard]] ApuSmuStatus prepare_mp1_for_unload();
  amd_fw::SmuStatus smu_status() const { return smu_status_; }

 private:
  amd_fw::IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  Chip chip_;
  uint64_t polls_;
  Optional<amd_fw::LegacyMailbox> legacy_;
  Optional<amd_fw::SwsmuMailbox> swsmu_;
  amd_fw::SmuStatus smu_status_ = amd_fw::SmuStatus::Ok;   // written on the single load path only
};

}  // namespace hardware::amd_gfx9
