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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPwr.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

namespace hardware::mali_csf {

namespace p = reg::pwr;
namespace c = reg::pwr_command;

uint64_t MaliCsfPwr::status() { return gpu_.read64_split(p::kPwrStatus); }
uint64_t MaliCsfPwr::present(PwrDomain domain) { return gpu_.read64_split(pwr_domain_base(domain)); }
uint64_t MaliCsfPwr::ready(PwrDomain domain) { return gpu_.read64_split(pwr_domain_base(domain) + 8); }

void MaliCsfPwr::enable_interrupts() {
  gpu_.write32(p::kPwrIrqClear, kPwrIrqEnabled);
  gpu_.write32(p::kPwrIrqMask, kPwrIrqEnabled);
}

void MaliCsfPwr::mask_interrupts() { gpu_.write32(p::kPwrIrqMask, 0); }

uint32_t MaliCsfPwr::take_command_errors() {
  const uint32_t raw = gpu_.read32(p::kPwrIrqRawstat) & kPwrIrqCommandErrors;
  const uint32_t noted = __atomic_fetch_and(&noted_, ~kPwrIrqCommandErrors, __ATOMIC_ACQ_REL) & kPwrIrqCommandErrors;
  if (raw) gpu_.write32(p::kPwrIrqClear, raw);
  return raw | noted;
}

Status MaliCsfPwr::soft_reset() {
  if ((status() & reg::pwr_status::kAllowSoftReset) == 0) [[unlikely]] return Status::NotAllowed;
  const uint32_t bit = reg::pwr_irq::kResetCompleted;
  __atomic_fetch_and(&noted_, ~bit, __ATOMIC_ACQ_REL);
  gpu_.write32(p::kPwrIrqClear, bit);
  gpu_.write32(p::kPwrCommand, pwr_command(c::kResetSoft, PwrDomain::L2));
  const bool done = driver::IRegisterSpace::poll(time_, kPwrResetTimeoutUs, kPwrResetPollUs, [&] {
    return (__atomic_load_n(&noted_, __ATOMIC_ACQUIRE) & bit) != 0 || (gpu_.read32(p::kPwrIrqRawstat) & bit) != 0;
  });
  if (!done) [[unlikely]] return Status::Timeout;
  __atomic_fetch_and(&noted_, ~bit, __ATOMIC_ACQ_REL);
  gpu_.write32(p::kPwrIrqClear, bit);
  return Status::Ok;
}

bool MaliCsfPwr::wait_transitions_idle(PwrDomain domain) {
  const uint32_t trans = pwr_domain_base(domain) + 0x10;
  return driver::IRegisterSpace::poll(time_, kPwrTransitionTimeoutUs, kPwrTransitionPollUs, [&] { return gpu_.read64_split(trans) == 0; });
}

Status MaliCsfPwr::transition(PwrDomain domain, uint64_t mask, bool up) {
  if (!wait_transitions_idle(domain)) [[unlikely]] return Status::Timeout;
  const uint64_t target = up ? mask : 0;
  if ((ready(domain) & mask) == target) return Status::Ok;
  if (mask != 0) gpu_.write64_split(p::kPwrCmdarg, mask);
  const uint32_t subdomain = domain == PwrDomain::Shader && ray_traversal_ ? c::kSubdomainRtu : 0;
  gpu_.write32(p::kPwrCommand, pwr_command(up ? c::kPowerUp : c::kPowerDown, domain, subdomain));
  const uint32_t ready_offset = pwr_domain_base(domain) + 8;
  if (!driver::IRegisterSpace::poll(time_, kPwrTransitionTimeoutUs, kPwrTransitionPollUs, [&] { return (gpu_.read64_split(ready_offset) & mask) == target; }))
      [[unlikely]]
    return Status::Timeout;
  return Status::Ok;
}

Status MaliCsfPwr::delegate(PwrDomain domain) {
  if (domain == PwrDomain::L2) [[unlikely]] return Status::InvalidArgument;
  const uint64_t allow = pwr_allow_bit(domain), delegated = pwr_delegated_bit(domain);
  const uint64_t now = status();
  if (now & delegated) return Status::Ok;
  if ((now & allow) == 0) [[unlikely]] return Status::NotAllowed;
  if (!wait_transitions_idle(domain)) [[unlikely]] return Status::Timeout;
  gpu_.write32(p::kPwrCommand, pwr_command(c::kDelegate, domain));
  if (!driver::IRegisterSpace::poll(time_, kPwrDelegationTimeoutUs, kPwrDelegationPollUs, [&] { return (status() & (allow | delegated)) == delegated; }))
      [[unlikely]]
    return Status::Timeout;
  return Status::Ok;
}

Status MaliCsfPwr::retract(PwrDomain domain) {
  if (domain == PwrDomain::L2) [[unlikely]] return Status::InvalidArgument;
  const uint64_t allow = pwr_allow_bit(domain), delegated = pwr_delegated_bit(domain);
  uint64_t now = 0;
  if (!driver::IRegisterSpace::poll(time_, kPwrRetractPendingTimeoutUs, 1, [&] {
        now = status();
        return (now & reg::pwr_status::kRetractPending) == 0;
      })) [[unlikely]]
    return Status::Timeout;
  if ((now & delegated) == 0) return Status::Ok;
  gpu_.write32(p::kPwrCommand, pwr_command(c::kRetract, domain));
  if (!driver::IRegisterSpace::poll(time_, kPwrDelegationTimeoutUs, kPwrDelegationPollUs, [&] { return (status() & (allow | delegated)) == allow; }))
      [[unlikely]]
    return Status::Timeout;
  return Status::Ok;
}

Status MaliCsfPwr::l2_power_on() {
  if ((status() & reg::pwr_status::kAllowL2) == 0) [[unlikely]] return Status::NotAllowed;
  const uint64_t l2 = present(PwrDomain::L2);
  if (l2 == 0) [[unlikely]] return Status::NotResponding;
  Status s = power_up(PwrDomain::L2, l2);
  if (s != Status::Ok) [[unlikely]] return s;
  s = delegate(PwrDomain::Shader);
  if (s != Status::Ok) [[unlikely]] return s;
  s = delegate(PwrDomain::Tiler);
  if (s != Status::Ok) [[unlikely]] {
    (void)retract(PwrDomain::Shader);   // (7.5: undo the first delegation; the TILER failure is what is reported)
    return s;
  }
  return Status::Ok;
}

Status MaliCsfPwr::force_off(PwrDomain domain) {
  const uint64_t on = ready(domain);
  if (on == 0) return Status::Ok;
  const Status s = retract(domain);
  if (s != Status::Ok) [[unlikely]] return s;
  return power_down(domain, on);
}

Status MaliCsfPwr::power_off() {
  if ((status() & reg::pwr_status::kAllowL2) == 0) [[unlikely]] return Status::NotAllowed;
  Status s = force_off(PwrDomain::Tiler);
  if (s != Status::Ok) [[unlikely]] return s;
  s = force_off(PwrDomain::Shader);
  if (s != Status::Ok) [[unlikely]] return s;
  return power_down(PwrDomain::L2, present(PwrDomain::L2));
}

Status MaliCsfPwr::inspect(PwrDomain domain, uint32_t endpoint, uint32_t* result) {
  if (endpoint >= 64) [[unlikely]] return Status::InvalidArgument;
  gpu_.write64_split(p::kPwrCmdarg, uint64_t{1} << endpoint);
  gpu_.write32(p::kPwrCommand, pwr_command(c::kInspect, domain));
  if (!driver::IRegisterSpace::poll(time_, kPwrTransitionTimeoutUs, kPwrDelegationPollUs, [&] { return (status() & reg::pwr_status::kInspectPending) == 0; }))
      [[unlikely]]
    return Status::Timeout;
  *result = gpu_.read32(p::kPwrCmdarg);
  return Status::Ok;
}

}  // namespace hardware::mali_csf
