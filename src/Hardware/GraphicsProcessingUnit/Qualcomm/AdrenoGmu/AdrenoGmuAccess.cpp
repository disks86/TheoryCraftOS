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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

// One window of section 6.3: poll the status back to back; a drop is answered with a 10 us wait, a rewrite and a barrier. True when a read
// showed the bit clear before `window_us` passed.
bool fence_window(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, uint32_t reg, uint32_t value, uint32_t mask) {
  const uint64_t start = time.now_us();
  for (;;) {
    if ((map.gmu_read(reg::gmu::kGmuAhbFenceStatus) & mask) == 0) return true;
    if (time.now_us() - start >= kFenceWindowUs) return false;   // (the GMU may legitimately need the whole window: no hint)
    time.delay_us(kFenceRetryDelayUs);
    map.gpu_write(reg, value);
    device_write_barrier();
  }
}

}  // namespace

void device_write_barrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__x86_64__)
  __builtin_ia32_mfence();
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

FencedWrite fenced_write(AdrenoGmuRegisterMap& map, PowerControl power, driver::ITimeSource& time, uint32_t reg, uint32_t value, uint32_t mask) {
  map.gpu_write(reg, value);
  device_write_barrier();
  if (power == PowerControl::Wrapper) return FencedWrite::Ok;   // no fence on GMU-wrapper chips
  if (fence_window(map, time, reg, value, mask)) return FencedWrite::Ok;
  map.gpu_write(reg, value);
  device_write_barrier();
  if (fence_window(map, time, reg, value, mask)) return FencedWrite::Delayed;
  return FencedWrite::Lost;
}

FencedWrite fenced_write64(AdrenoGmuRegisterMap& map, PowerControl power, driver::ITimeSource& time, uint32_t reg, uint64_t value, uint32_t mask) {
  const FencedWrite low = fenced_write(map, power, time, reg, static_cast<uint32_t>(value), mask);
  if (low == FencedWrite::Lost) [[unlikely]] return low;
  const FencedWrite high = fenced_write(map, power, time, reg + 1, static_cast<uint32_t>(value >> 32), mask);
  return high == FencedWrite::Ok ? low : high;
}

void set_keepalive(AdrenoGmuRegisterMap& map, bool on) { map.gmu_write(map.set().keepalive, on ? 1u : 0u); }
void set_preempt_keepalive(AdrenoGmuRegisterMap& map, bool on) { map.gmu_write(map.set().preempt_keepalive, on ? 1u : 0u); }

bool wait_fence_allow(AdrenoGmuRegisterMap& map, driver::ITimeSource& time) {
  return map.gmu_poll(reg::gmu::kGmuAoAhbFenceCtrl, 0xffffffffu, 0, time, 100, 1);
}

}  // namespace hardware::adreno_gmu
