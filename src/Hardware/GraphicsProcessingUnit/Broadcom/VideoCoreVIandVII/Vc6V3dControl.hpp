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

// The register sequences of V3D itself that are not jobs (docs/Hardware/Broadcom/VideoCoreVIandVII.md): the invariant state (7.2), the
// interrupt sources and masks (7.4, 14.2), cache invalidation and cleaning (10.5, GFXH-1897), the SMS power and reset sequencer of 7.1 (15.2),
// the bridge reset of 3.3 and 4.1 (15.4, GFXH-1383), the GCA safe shutdown of 3.3 (15.3 step 5) and the AXI idling through the GMP (15.3 step 4).
//
// Every wait goes through the ITimeSource and has the document's 100 ms limit; a timeout is returned, never ignored.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dRegisters.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::vc6_v3d {

inline constexpr uint64_t kSequenceTimeoutUs = 100'000;   // every wait of sections 10.5, 15.2 and 15.3
inline constexpr uint64_t kSequencePollUs = 10;

// --- 7.2

// MISCCFG.OVRTMUOUT below 4.1, then L2TFLSTA = 0 and L2TFLEND = ~0.
void write_invariant_state(driver::IRegisterSpace& core, uint32_t version);

// --- 7.4 / 14.2

// The bit of a core interrupt on this version (reg::kNone when it does not exist).
constexpr uint32_t core_bit(reg::Versioned bit, uint32_t version) {
  const uint32_t n = bit.at(version);
  return n == reg::kNone ? 0 : 1u << n;
}
// OUTOMEM, FLDONE, FRDONE, CSDDONE, and GMPV below 7.1.
uint32_t core_interrupt_sources(uint32_t version);
// MMU_WRV, MMU_PTI, MMU_CAP, TFUC, and GMPV on 7.1.
uint32_t hub_interrupt_sources(uint32_t version);
// Section 7.4 for the core block and the hub block: clear everything pending, INT_MSK_SET = ~sources, INT_MSK_CLR = sources.
void enable_interrupts(driver::IRegisterSpace& hub, driver::IRegisterSpace& core, uint32_t version);
// Mask every source of both blocks and clear what is pending (section 15.3 step 2, 15.4 step 2).
void mask_interrupts(driver::IRegisterSpace& hub, driver::IRegisterSpace& core);

// --- 10.5

enum class CacheStatus : uint8_t { Ok, FlushBusyTimeout, WriteCombinerTimeout, CleanTimeout, GcaTimeout };
const char* cache_status_name(CacheStatus status);

// The caches of one core (and the GCA L3 below 4.1). invalidate() and clean() are serialized by one lock (section 10.5: an invalidate never
// starts while a clean is waited for), so call them from threads only, never from the fast interrupt routine.
class Vc6V3dCaches {
 public:
  // `gca` is the GCA window (below 4.1) or nullptr.
  Vc6V3dCaches(driver::IRegisterSpace& core, driver::IRegisterSpace* gca, driver::ITimeSource& time, uint32_t version)
      : core_(core), gca_(gca), time_(time), version_(version) {}

  // Before every bin, render and CSD job, from the outside in: GCA L3 (below 4.1), L2T flush (write back and invalidate; no wait), slice caches.
  void invalidate();
  // After a job that wrote through the TMU: below 7.1 wait for any flush in flight (GFXH-1897), flush the TMU write combiner and wait, then clean
  // the L2T (write back, keep) and wait. Each wait 100 ms.
  [[nodiscard]] CacheStatus clean();

 private:
  driver::IRegisterSpace& core_;
  driver::IRegisterSpace* gca_;
  driver::ITimeSource& time_;
  uint32_t version_;
  kernel::Mutex lock_;
};

// --- 15.2 SMS (7.1)

enum class SmsStatus : uint8_t { Ok, PowerOnTimeout, ResetTimeout, PowerOffTimeout };
const char* sms_status_name(SmsStatus status);
// Power on: TEE_CS = CLEAR_POWER_OFF, wait for STATE idle, then the reset below.
[[nodiscard]] SmsStatus sms_power_on(driver::IRegisterSpace& sms, driver::ITimeSource& time);
// Reset: REE_CS.STATE = 4, wait until STATE is neither "isolating for reset" nor "resetting".
[[nodiscard]] SmsStatus sms_reset(driver::IRegisterSpace& sms, driver::ITimeSource& time);
// Power off: TEE_CS = POWER_OFF, wait for STATE "powered off".
[[nodiscard]] SmsStatus sms_power_off(driver::IRegisterSpace& sms, driver::ITimeSource& time);

// --- 15.4 bridge reset (3.3 and 4.1 without a reset controller)

enum class BridgeStatus : uint8_t { Ok, UnknownRevision };
// Major revision 2 (BCM7268): SW_INIT_0 = V3D_CLK_108_SW_INIT then 0, then HUB_AXICFG = 0xf (GFXH-1383). Major revision 7 (BCM7278): SW_INIT_1 the
// same way. Any other revision: nothing is written and UnknownRevision is returned.
[[nodiscard]] BridgeStatus bridge_reset(driver::IRegisterSpace& bridge, driver::IRegisterSpace& hub);

// --- 15.3 step 4 and 5

// GMP_CFG = STOP_REQ in the version's window (core below 7.1, hub on 7.1; section 16 notes Linux's mistake here), then wait until RD_COUNT,
// WR_COUNT and CFG_BUSY are 0. False on a timeout (STOP_REQ stays set: the caller undoes it with gmp_release()).
[[nodiscard]] bool gmp_stop(driver::IRegisterSpace& hub, driver::IRegisterSpace& core, driver::ITimeSource& time, uint32_t version);
// Clears STOP_REQ again after a failed suspend (section 15.3 rollback).
void gmp_release(driver::IRegisterSpace& hub, driver::IRegisterSpace& core, uint32_t version);
// GCA_SAFE_SHUTDOWN = EN, wait until SAFE_SHUTDOWN_ACK has both low bits.
[[nodiscard]] bool gca_safe_shutdown(driver::IRegisterSpace& gca, driver::ITimeSource& time);

}  // namespace hardware::vc6_v3d
