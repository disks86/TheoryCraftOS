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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Survivability.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint8_t u8(SurvivabilityState s) { return static_cast<uint8_t>(s); }
constexpr uint8_t u8(SurvivabilityCause c) { return static_cast<uint8_t>(c); }

}  // namespace

const char* wedge_recovery_name(WedgeRecovery recovery) {
  switch (recovery) {
    case WedgeRecovery::VendorSpecific: return "vendor-specific";
    case WedgeRecovery::RebindOrBusReset: return "rebind or bus reset";
    case WedgeRecovery::ColdReset: return "cold reset";
    case WedgeRecovery::None: return "none";
  }
  return "?";
}

const char* survivability_state_name(SurvivabilityState state) {
  switch (state) {
    case SurvivabilityState::Normal: return "normal";
    case SurvivabilityState::Boot: return "boot survivability";
    case SurvivabilityState::Runtime: return "runtime survivability";
  }
  return "?";
}

IntelXe2Survivability::IntelXe2Survivability(IntelXe2Mmio& mmio, IntelXe2Pcode& pcode, IXe2WedgeSink& wedge, Xe2Platform platform,
                                             bool virtual_function)
    : mmio_(mmio),
      pcode_(pcode),
      wedge_(wedge),
      platform_(platform),
      supported_(platform_properties(platform).discrete),
      virtual_function_(virtual_function) {}

void IntelXe2Survivability::publish(const PcodeScratch& scratch) {
  uint8_t expected = 0;
  // Written once: the boot check publishes only when it did not decide Normal, and runtime survivability only from Normal.
  if (!__atomic_compare_exchange_n(&published_, &expected, 2, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) [[unlikely]] return;
  // published_ is 2 ("being written") only inside this function, and readers test for 1.
  scratch_ = scratch;
  __atomic_store_n(&published_, 1, __ATOMIC_RELEASE);
}

bool IntelXe2Survivability::scratch(PcodeScratch* out) const {
  if (__atomic_load_n(&published_, __ATOMIC_ACQUIRE) != 1) return false;
  *out = scratch_;
  return true;
}

SurvivabilityBoot IntelXe2Survivability::boot_check(bool forced, uint64_t ready_timeout_us) {
  SurvivabilityBoot result;
  // 7.1 step 5 is for discrete parts, and the rest of 7.1 from step 5 on is for a physical function (step 4).
  if (!supported_ || virtual_function_) return result;
  result.waited = true;
  bool downgrade = false;
  result.pcode = pcode_.wait_discrete_ready(ready_timeout_us, &downgrade);
  link_downgrade_ = downgrade;
  if (result.pcode == PcodeStatus::Dead) [[unlikely]] {
    result.decision = SurvivabilityDecision::FailProbe;
    return result;
  }
  const PcodeScratch words = read_scratch(mmio_);
  const bool ready = result.pcode == PcodeStatus::Ok;
  result.decision = decide_survivability(ready, words, forced, false);
  if (result.decision == SurvivabilityDecision::Normal) return result;
  publish(words);   // kept for the log either way (a failed probe logs the words, 15.6)
  if (result.decision == SurvivabilityDecision::Enter) {
    const SurvivabilityCause cause = words.boot != BootStatus::NoFailure ? SurvivabilityCause::BootFailure : SurvivabilityCause::Forced;
    __atomic_store_n(&cause_, u8(cause), __ATOMIC_RELEASE);
    __atomic_store_n(&state_, u8(SurvivabilityState::Boot), __ATOMIC_RELEASE);
  }
  return result;
}

bool IntelXe2Survivability::allowed(Xe2Service service) const {
  const Xe2PlatformProperties& p = platform_properties(platform_);
  bool present = true;   // the part exists on this platform at all
  switch (service) {
    case Xe2Service::CscHeci: present = p.csc_heci; break;
    case Xe2Service::SocRemapper: present = p.soc_remapper_telemetry || p.soc_remapper_sysctrl; break;
    case Xe2Service::HardwareMonitor: present = p.pcode_power_and_thermal; break;
    case Xe2Service::Nvm: present = p.nvm; break;
    case Xe2Service::I2c:
    case Xe2Service::I2cInterrupt: present = p.i2c; break;
    case Xe2Service::Display: present = p.has_display; break;
    case Xe2Service::Gt:
    case Xe2Service::Guc:
    case Xe2Service::MemoryManager:
    case Xe2Service::Count: break;
  }
  if (service == Xe2Service::Count || !present) return false;
  const SurvivabilityState s = state();
  if (s == SurvivabilityState::Normal) return true;
  switch (service) {
    case Xe2Service::CscHeci:
    case Xe2Service::SocRemapper:
    case Xe2Service::HardwareMonitor:
    case Xe2Service::I2c: return true;
    case Xe2Service::Nvm: return fdo_mode();
    // Boot survivability starts the I2C controller without its interrupt (15.6); in runtime survivability it was already running.
    case Xe2Service::I2cInterrupt: return s == SurvivabilityState::Runtime;
    default: return false;
  }
}

void IntelXe2Survivability::request(SurvivabilityCause cause) {
  uint8_t expected = 0;
  // The first request wins; a second one before process_pending() adds nothing (the same words are read, the same wedge declared).
  if (!__atomic_compare_exchange_n(&pending_, &expected, u8(cause), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    __atomic_fetch_add(&dropped_, 1, __ATOMIC_RELAXED);
  }
}

void IntelXe2Survivability::csc_firmware_error(uint32_t error_bits) {
  if (error_bits == 0) [[unlikely]] return;
  request(SurvivabilityCause::CscFatalError);
}

void IntelXe2Survivability::ras_csc_firmware_error() { request(SurvivabilityCause::RasCscFirmwareError); }

bool IntelXe2Survivability::process_pending() {
  uint8_t idle = 0;
  if (!__atomic_compare_exchange_n(&processing_, &idle, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return false;
  bool entered = false;
  const uint8_t cause = __atomic_exchange_n(&pending_, 0, __ATOMIC_ACQ_REL);
  if (cause != 0) {
    uint8_t normal = u8(SurvivabilityState::Normal);
    if (!supported_ || virtual_function_) [[unlikely]] {
      __atomic_fetch_add(&dropped_, 1, __ATOMIC_RELAXED);   // no survivability mode here (15.6: discrete physical functions only)
    } else if (__atomic_load_n(&state_, __ATOMIC_ACQUIRE) != normal) {
      __atomic_fetch_add(&dropped_, 1, __ATOMIC_RELAXED);   // already in the mode
    } else {
      publish(read_scratch(mmio_));
      __atomic_store_n(&cause_, cause, __ATOMIC_RELEASE);
      __atomic_store_n(&state_, u8(SurvivabilityState::Runtime), __ATOMIC_RELEASE);
      wedge_.declare_wedged(WedgeRecovery::VendorSpecific);
      entered = true;
    }
  }
  __atomic_store_n(&processing_, 0, __ATOMIC_RELEASE);
  return entered;
}

}  // namespace hardware::intel_xe2
