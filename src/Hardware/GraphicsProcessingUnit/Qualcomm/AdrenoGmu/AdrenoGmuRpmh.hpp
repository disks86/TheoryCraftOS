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

// The GPU's resource state coordinator (RSCC) and power domain controller (PDC) (docs/Hardware/Qualcomm/AdrenoGmu.md section 15.8, and the
// "RPMh off" step of section 15.6):
//
// - RPMh init, once at probe: the RSCC registers and sequencer microcode, the PDC sequencer and its two TCS command sets on chips whose PDC the
//   host programs, then the PDC enable. Skipped on A8xx (the AOP sets it up) and on nodes without a `gmu_pdc` resource (as Linux does).
// - RSC start (at firmware start, only when the last stop put the RSC to sleep) and RSC stop (only when the firmware was started).
// - RPMh off: the wait for every RSCC TCS to go idle before a forced power-off.
//
// The PDC TCS commands vote the MX and CX ARCs and the XO clock. Their RPMh addresses come from cmd-db (`mx.lvl`, `cx.lvl`, `xo.lvl`) when the
// caller has a command database, as KGSL does; without one, the fixed values Linux writes (correct on the SoCs Linux supports) are used.
//
// Not locked: the GMU instance serializes these with its other boot and power steps.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"

namespace hardware::adreno_gmu {

// The RPMh addresses the PDC TCS commands write: command 0 the MX ARC, command 1 the CX ARC, command 2 the XO clock.
struct PdcAddresses {
  uint32_t mx = 0, cx = 0, xo = 0;
};
// Linux's fixed values: MX 0x30010, CX 0x30000, XO 0x30090 (A618, A640 family), 0x300a0 (A619) or 0x30080 (others).
PdcAddresses fixed_pdc_addresses(const ChipInfo& chip);
// From cmd-db. NoResource when one of the three names is missing.
[[nodiscard]] VoteStatus command_db_pdc_addresses(IAdrenoGmuCommandDb& db, PdcAddresses* out);

// The RSCC sequencer microcode (five words) and the PDC sequencer microcode (five words) of section 15.8.
ArrayView<const uint32_t> rscc_sequencer_words(const ChipInfo& chip);
ArrayView<const uint32_t> pdc_sequencer_words();

enum class RpmhStatus : uint8_t {
  Ok,
  Skipped,          // A8xx, or the node has no `gmu_pdc`: nothing to program (not an error)
  NoRscc,           // the chip has an RSCC but the map has none
  NoPdcSequencer,   // the host must program the PDC but the node has no `gmu_pdc_seq`
  WindowTooSmall,   // the `gmu_pdc` or `gmu_pdc_seq` window does not reach the registers written
  NoResource,       // cmd-db lacks mx.lvl, cx.lvl or xo.lvl
  Timeout,          // a poll of RSC start, RSC stop or RPMh off ran out
};
const char* rpmh_status_name(RpmhStatus status);

class AdrenoGmuRpmh {
 public:
  static constexpr uint64_t kPollUs = 100;
  static constexpr uint64_t kTimeoutUs = 10'000;
  static constexpr uint64_t kShortTimeoutUs = 1'000;   // TCS3, TCS7 and TCS9 in RPMh off

  // RPMh init (section 15.8). `db` may be null (fixed PDC addresses).
  [[nodiscard]] RpmhStatus init(AdrenoGmuRegisterMap& map, const ChipInfo& chip, IAdrenoGmuCommandDb* db);

  // RSC start: nothing when the RSC is awake (after probe, and after a stop that was not reached); otherwise RSCC_CONTROL_REQ = 2, wait for
  // RSCC_CONTROL_ACK bit 1 and for SEQ_BUSY_DRV0 to read 0, RSCC_CONTROL_REQ = 0. The RSC counts as awake afterwards, also after a timeout
  // (the caller fails the boot and stops again).
  [[nodiscard]] RpmhStatus start(AdrenoGmuRegisterMap& map, driver::ITimeSource& time);
  // RSC stop: nothing unless the firmware was started (mark_firmware_started()); otherwise RSCC_CONTROL_REQ = 1, wait for RSC_STATUS0_DRV0
  // bit 16 (bit 30 on the A840 and the A850 family), RSCC_CONTROL_REQ = 0, and the RSC counts as asleep (also after a timeout: the next start
  // then wakes it explicitly). Before the request it reads the firmware's log write index (GENERAL_9, PWR_COL_CP_RESP on A6xx; the core is
  // already held in reset), which KGSL gives back to the next boot so the log continues across slumber (Hfi.md section 3).
  [[nodiscard]] RpmhStatus stop(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time);
  void mark_firmware_started() { firmware_started_ = true; }
  bool asleep() const { return asleep_; }
  bool firmware_started() const { return firmware_started_; }
  // The log write index read at the last stop (0 before the first one).
  uint32_t saved_log_write_index() const { return saved_log_write_index_; }

  // RPMh off (section 15.6 step 4): waits for TCS0-3 (TCS0-9, 4 dwords higher, on chips with the extended RSCC) to report idle (bit 0), every
  // 100 us, 10 ms each (1 ms for TCS3, TCS7, TCS9). Every TCS is waited for even after one timed out; `first_busy` (optional) gets the first
  // TCS that did not go idle.
  [[nodiscard]] static RpmhStatus wait_tcs_idle(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time,
                                                uint32_t* first_busy = nullptr);

 private:
  bool asleep_ = false;
  bool firmware_started_ = false;
  uint32_t saved_log_write_index_ = 0;
};

}  // namespace hardware::adreno_gmu
