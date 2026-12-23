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

// The v14 PWR_CONTROL block (docs/Hardware/Arm/MaliValhallCsf.md 5.3, 7.4, 7.5, 7.6): soft reset, domain power transitions, delegation of the
// shader and tiler domains to the firmware and their retraction, L2 power on and off, and INSPECT.
//
//   MaliCsfPwr pwr(gpu, time, info.ray_traversal());
//   pwr.enable_interrupts();                          // 7.1 step 5
//   if (pwr.soft_reset() != Status::Ok) ...            // 7.4
//   if (pwr.l2_power_on() != Status::Ok) ...           // 7.5: L2 up, SHADER then TILER delegated
//   ...
//   if (pwr.power_off() != Status::Ok) ...             // 7.6: TILER and SHADER forced off, then the L2
//
// Serialized by the owner (the device's reset and power paths). Reset completion is polled in PWR_IRQ_RAWSTAT; the interrupt thread hands a bit it
// cleared first over with note_interrupt_bits(), as MaliCsfGpuControl does.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"

namespace hardware::mali_csf {

// Power domains (5.3) and the base of each domain's PRESENT / READY (+8) / PWRTRANS (+0x10) / PWRACTIVE (+0x18) block.
enum class PwrDomain : uint8_t { L2 = 0, Tiler = 1, Shader = 8, Neural = 9, Base = 14, Stack = 15 };
constexpr uint32_t pwr_domain_base(PwrDomain domain) {
  switch (domain) {
    case PwrDomain::L2: return 0x900;
    case PwrDomain::Tiler: return 0x940;
    case PwrDomain::Shader: return 0xA00;
    case PwrDomain::Neural: return 0xA40;
    case PwrDomain::Base: return 0xB80;
    case PwrDomain::Stack: return 0xBC0;
  }
  return 0;
}
// PWR_COMMAND value: command | domain << 8 | subdomain << 16.
constexpr uint32_t pwr_command(uint32_t command, PwrDomain domain, uint32_t subdomain = 0) {
  return (command & 0xFF) | (uint32_t{static_cast<uint8_t>(domain)} & 0xF) << 8 | (subdomain & 0xFF) << 16;
}
// PWR_STATUS ALLOW(d) and DELEGATED(d) bits (bit d and bit 16 + d).
constexpr uint64_t pwr_allow_bit(PwrDomain domain) { return uint64_t{1} << static_cast<uint8_t>(domain); }
constexpr uint64_t pwr_delegated_bit(PwrDomain domain) { return uint64_t{1} << (16 + static_cast<uint8_t>(domain)); }

// The PWR_IRQ bits the unit unmasks: 0..5, and both readings of COMMAND_NOT_ALLOWED / COMMAND_INVALID (30/31 by panthor and kbase's register
// description, 6/7 by kbase's mask macros; section 5.3 says to unmask and clear both pairs until a hardware test settles it).
inline constexpr uint32_t kPwrIrqEnabled = 0x3Fu | (1u << 6) | (1u << 7) | (1u << 30) | (1u << 31);
inline constexpr uint32_t kPwrIrqCommandErrors = (1u << 6) | (1u << 7) | (1u << 30) | (1u << 31);

inline constexpr uint64_t kPwrResetTimeoutUs = 500'000;
inline constexpr uint64_t kPwrTransitionTimeoutUs = 2'000'000, kPwrTransitionPollUs = 100;
inline constexpr uint64_t kPwrDelegationTimeoutUs = 2'000'000, kPwrDelegationPollUs = 10;
inline constexpr uint64_t kPwrRetractPendingTimeoutUs = 2'000;
inline constexpr uint64_t kPwrResetPollUs = 100;

class MaliCsfPwr {
 public:
  // `ray_traversal`: GPU_FEATURES bit 5, which makes SHADER commands carry the RTU subdomain (7.5 step 3).
  MaliCsfPwr(driver::IRegisterSpace& gpu, driver::ITimeSource& time, bool ray_traversal) : gpu_(gpu), time_(time), ray_traversal_(ray_traversal) {}
  MaliCsfPwr(const MaliCsfPwr&) = delete;
  MaliCsfPwr& operator=(const MaliCsfPwr&) = delete;

  uint64_t status();                                  // PWR_STATUS (64-bit, LO then HI)
  uint64_t present(PwrDomain domain);
  uint64_t ready(PwrDomain domain);

  // Clears and unmasks kPwrIrqEnabled (7.1 step 5); mask_interrupts() for suspend (15.2 step 6).
  void enable_interrupts();
  void mask_interrupts();

  // 7.4: NotAllowed without ALLOW_SOFT_RESET; Timeout when RESET_COMPLETED does not arrive within 500 ms.
  [[nodiscard]] Status soft_reset();
  // 7.5 transition of `domain` to `mask` on (up) or off. Timeout when PWRTRANS does not settle or READY does not reach the target within 2 s.
  [[nodiscard]] Status power_up(PwrDomain domain, uint64_t mask) { return transition(domain, mask, true); }
  [[nodiscard]] Status power_down(PwrDomain domain, uint64_t mask) { return transition(domain, mask, false); }
  // 7.5: hand `domain` (never the L2) to the firmware. NotAllowed without ALLOW(d); Timeout as above.
  [[nodiscard]] Status delegate(PwrDomain domain);
  // 7.6: take `domain` back. Nothing to do when it is not delegated. Timeout when RETRACT_PENDING stays set 2 ms or the retraction does not show
  // within 2 s.
  [[nodiscard]] Status retract(PwrDomain domain);
  // 7.5: NotAllowed without ALLOW_L2; the L2 up (L2_PRESENT), then SHADER and TILER delegated; SHADER retracted again when TILER fails.
  [[nodiscard]] Status l2_power_on();
  // 7.6: NotAllowed (and nothing done) without ALLOW_L2. TILER, then SHADER forced off; any failure stops there with the L2 still on; then the L2.
  [[nodiscard]] Status power_off();
  // INSPECT (5.3): the status of `endpoint` of `domain` from the low 32 bits of PWR_CMDARG. Timeout when INSPECT_PENDING stays set 2 s.
  [[nodiscard]] Status inspect(PwrDomain domain, uint32_t endpoint, uint32_t* result);

  void note_interrupt_bits(uint32_t bits) { __atomic_fetch_or(&noted_, bits, __ATOMIC_ACQ_REL); }
  // COMMAND_NOT_ALLOWED / COMMAND_INVALID seen in RAWSTAT since the last call (either bit pair); cleared by the read.
  uint32_t take_command_errors();

 private:
  [[nodiscard]] Status transition(PwrDomain domain, uint64_t mask, bool up);
  [[nodiscard]] Status force_off(PwrDomain domain);
  [[nodiscard]] bool wait_transitions_idle(PwrDomain domain);

  driver::IRegisterSpace& gpu_;
  driver::ITimeSource& time_;
  bool ray_traversal_;
  uint32_t noted_ = 0;
};

}  // namespace hardware::mali_csf
