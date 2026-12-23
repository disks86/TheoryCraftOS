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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

namespace hardware::mali_csf {

namespace g = reg::gpu;

const char* exception_name(uint8_t code) {
  for (const reg::ExceptionName& e : reg::kExceptions)
    if (code >= e.first && code <= e.last) return e.name;
  return "unknown";
}

uint64_t MaliCsfGpuControl::read_counter(uint32_t offset) {
  uint32_t high = gpu_.read32(offset + 4);
  uint32_t low = 0;
  for (uint32_t attempt = 0; attempt < 8; ++attempt) {
    low = gpu_.read32(offset);
    const uint32_t again = gpu_.read32(offset + 4);
    if (again == high) break;
    high = again;
  }
  return uint64_t{high} << 32 | low;
}

void MaliCsfGpuControl::enable_interrupts() {
  gpu_.write32(g::kGpuIrqClear, kGpuIrqEnabled);
  gpu_.write32(g::kGpuIrqMask, kGpuIrqEnabled);
}

void MaliCsfGpuControl::mask_interrupts() { gpu_.write32(g::kGpuIrqMask, 0); }

uint64_t MaliCsfGpuControl::l2_present() { return read64(g::kL2Present); }

void MaliCsfGpuControl::clear_completion(uint32_t bit) {
  __atomic_fetch_and(&noted_, ~bit, __ATOMIC_ACQ_REL);
  gpu_.write32(g::kGpuIrqClear, bit);
}

Status MaliCsfGpuControl::wait_completion(uint32_t bit, uint64_t timeout_us, uint64_t interval_us) {
  // (poll() reads once more after the timeout: the "check RAWSTAT once more" rule of 6)
  bool dead = false;
  const bool seen = driver::IRegisterSpace::poll(time_, timeout_us, interval_us, [&] {
    if (__atomic_load_n(&noted_, __ATOMIC_ACQUIRE) & bit) return true;
    const uint32_t raw = gpu_.read32(g::kGpuIrqRawstat);
    dead = raw == 0xFFFFFFFFu;   // (a block without power reads all-ones: not a completion)
    return dead || (raw & bit) != 0;
  });
  if (dead) [[unlikely]] return Status::NotResponding;
  if (!seen) [[unlikely]] return Status::Timeout;
  clear_completion(bit);
  return Status::Ok;
}

Status MaliCsfGpuControl::soft_reset() {
  const uint32_t bit = reg::gpu_irq::kResetCompleted;
  clear_completion(bit);
  gpu_.write32(g::kGpuCmd, kGpuCmdSoftReset);
  return wait_completion(bit, kResetTimeoutUs, kResetPollUs);
}

bool MaliCsfGpuControl::wait_l2(uint64_t mask, bool ready_target_on, uint64_t present) {
  return driver::IRegisterSpace::poll(time_, kL2TimeoutUs, kL2PollUs, [&] {
    if ((read64(g::kL2Pwrtrans) & mask) != 0) return false;
    const uint64_t ready = read64(g::kL2Ready);
    return ready_target_on ? ready == present : (ready & mask) == 0;
  });
}

Status MaliCsfGpuControl::l2_power_on(const L2Config& config) {
  if (power_family(id_) != PowerFamily::GpuControl) [[unlikely]] return Status::Unsupported;
  if (config.coherency != kCoherencyAceLite && config.coherency != kCoherencyNone) [[unlikely]] return Status::InvalidArgument;
  gpu_.write32(g::kCoherencyEnable, config.coherency);
  asn_hash_skipped_ = false;
  if (config.asn_hash) {
    if (id_.arch_major < 11) {
      asn_hash_skipped_ = true;   // (7.3 step 2: not supported before v11; panthor logs and goes on)
    } else {
      for (uint32_t i = 0; i < 3; ++i) gpu_.write32(g::kAsnHash + 4 * i, config.asn_hash_values[i]);
      gpu_.update32(g::kL2Config, 1u << 24, 1u << 24);   // ASN_HASH_ENABLE
    }
  }
  const uint64_t present = l2_present();
  if (present == 0) [[unlikely]] return Status::NotResponding;
  if (!driver::IRegisterSpace::poll(time_, kL2TimeoutUs, kL2PollUs, [&] { return (read64(g::kL2Pwrtrans) & present) == 0; })) [[unlikely]]
    return Status::Timeout;
  write64(g::kL2Pwron, present);
  if (!wait_l2(present, true, present)) [[unlikely]] return Status::Timeout;
  return Status::Ok;
}

Status MaliCsfGpuControl::l2_power_off() {
  if (power_family(id_) != PowerFamily::GpuControl) [[unlikely]] return Status::Unsupported;
  const uint64_t present = l2_present();
  if (present == 0) [[unlikely]] return Status::NotResponding;
  if (!driver::IRegisterSpace::poll(time_, kL2TimeoutUs, kL2PollUs, [&] { return (read64(g::kL2Pwrtrans) & present) == 0; })) [[unlikely]]
    return Status::Timeout;
  write64(g::kL2Pwroff, present);
  if (!wait_l2(present, false, present)) [[unlikely]] return Status::Timeout;
  return Status::Ok;
}

Status MaliCsfGpuControl::flush_caches(uint32_t l2, uint32_t lsc, uint32_t other) {
  if (l2 > kFlushCleanInvalidate || lsc > kFlushCleanInvalidate || other > kFlushCleanInvalidate) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(flush_mutex_);
  const uint32_t bit = reg::gpu_irq::kCleanCachesCompleted;
  clear_completion(bit);
  gpu_.write32(g::kGpuCmd, flush_caches_command(l2, lsc, other));
  return wait_completion(bit, kFlushTimeoutUs, kFlushPollUs);
}

Status MaliCsfGpuControl::flush_pa_range(uint64_t first, uint64_t last, uint32_t mode, bool l2, bool lsc, bool other) {
  if (id_.arch_major < 12) [[unlikely]] return Status::Unsupported;
  if (last < first || mode > kFlushCleanInvalidate) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(flush_mutex_);
  const uint32_t bit = reg::gpu_irq::kFlushPaRangeCompleted;
  clear_completion(bit);
  write64(g::kGpuCommandArg0, first);
  write64(g::kGpuCommandArg1, last);
  gpu_.write32(g::kGpuCmd, flush_pa_range_command(mode, l2, lsc, other));
  return wait_completion(bit, kFlushTimeoutUs, kFlushPollUs);
}

GpuFault MaliCsfGpuControl::read_fault() {
  const uint32_t status = gpu_.read32(g::kGpuFaultstatus);
  return decode_gpu_fault(status, read64(g::kGpuFaultaddress));
}

}  // namespace hardware::mali_csf
