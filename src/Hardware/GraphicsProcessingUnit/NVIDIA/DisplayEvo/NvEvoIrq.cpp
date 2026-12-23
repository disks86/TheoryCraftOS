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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"

namespace hardware::nv_evo {

namespace {

constexpr uint32_t kFlagVbiosRelease = 1, kFlagPvideo = 2, kFlagDeviceLost = 4;

inline void fold(uint32_t& target, uint32_t bits) {
  if (bits != 0) __atomic_fetch_or(&target, bits, __ATOMIC_RELEASE);
}
inline uint32_t take(uint32_t& source) { return __atomic_exchange_n(&source, 0u, __ATOMIC_ACQ_REL); }

}  // namespace

NvEvoPmcBits nv_evo_pmc_bits(const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::None: return {};
    case NvEvoFamily::Nv04: return {chip.chipset < 0x10 ? 0x01010000u : 0x03010000u, 0};
    default: return {0x04000000u, 0x00200000u};
  }
}

NvEvoIrq::NvEvoIrq(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context, NvEvoGpio* gpio, NvEvoAuxInterrupts* aux,
                   INvEvoEventSink& sink)
    : bar0_(bar0), chip_(chip), context_(context), gpio_(gpio), aux_(aux), sink_(sink), pmc_(nv_evo_pmc_bits(chip)) {}

NvEvoIrq::~NvEvoIrq() { stop(); }

bool NvEvoIrq::start(const char* name) { return work_.start(name, &NvEvoIrq::deferred_routine, this); }

void NvEvoIrq::stop() { work_.stop(); }

void NvEvoIrq::push_exception(const NvEvoException& e) {
  // Only the holder of in_fast_ produces, so head_ has one writer; tail_ is read with acquire to see the consumer's progress.
  const uint32_t head = __atomic_load_n(&head_, __ATOMIC_RELAXED);
  const uint32_t tail = __atomic_load_n(&tail_, __ATOMIC_ACQUIRE);
  if (head - tail >= kRing) [[unlikely]] {
    __atomic_fetch_add(&dropped_, 1u, __ATOMIC_RELAXED);
    return;
  }
  ring_[head & (kRing - 1)] = e;
  __atomic_store_n(&head_, head + 1, __ATOMIC_RELEASE);
}

bool NvEvoIrq::service_display() {
  NvEvoInterruptReport report;
  const NvEvoStatus s = nv_evo_service_interrupt(bar0_, chip_, context_, report);
  if (s == NvEvoStatus::DeviceLost) [[unlikely]] {
    fold(flags_, kFlagDeviceLost);
    return true;
  }
  if (s != NvEvoStatus::Ok || !report.any) return false;
  fold(vblank_, report.vblank_heads);
  fold(supervisor_, report.supervisor);
  fold(flags_, (report.vbios_release ? kFlagVbiosRelease : 0u) | (report.pvideo ? kFlagPvideo : 0u));
  fold(error_disp_, report.error_disp);
  for (uint32_t i = 0; i < 3; ++i) fold(awaken_[i], report.awaken[i]);
  for (uint32_t i = 0; i < report.exception_count; ++i) push_exception(report.exceptions[i]);
  if (report.exceptions_dropped != 0) [[unlikely]] __atomic_fetch_add(&dropped_, report.exceptions_dropped, __ATOMIC_RELAXED);
  return true;
}

bool NvEvoIrq::service_gpio_aux() {
  bool any = false;
  if (gpio_) {
    NvEvoGpioEvents ev;
    const NvEvoStatus s = gpio_->service_interrupt(ev);
    if (s == NvEvoStatus::DeviceLost) [[unlikely]] {
      fold(flags_, kFlagDeviceLost);
      return true;
    }
    if (s == NvEvoStatus::Ok && ev.any()) {
      fold(gpio_rising_, ev.rising);
      fold(gpio_falling_, ev.falling);
      any = true;
    }
  }
  if (aux_) {
    NvEvoAuxEvents ev;
    const NvEvoStatus s = aux_->service(ev);
    if (s == NvEvoStatus::DeviceLost) [[unlikely]] {
      fold(flags_, kFlagDeviceLost);
      return true;
    }
    if (s == NvEvoStatus::Ok && ev.any()) {
      fold(aux_events_, ev.nibbles);
      any = true;
    }
  }
  return any;
}

bool NvEvoIrq::fast(uint32_t pmc_status) {
  const bool display = (pmc_status & pmc_.display) != 0;
  const bool gpio_aux = (pmc_status & pmc_.gpio_aux) != 0;
  if (!display && !gpio_aux) return false;
  // One caller at a time reads the status registers (another core in the routine, or poll() racing the line).
  if (__atomic_exchange_n(&in_fast_, 1u, __ATOMIC_ACQUIRE) != 0) return true;
  bool handled = false;
  if (display) handled |= service_display();
  if (gpio_aux) handled |= service_gpio_aux();
  __atomic_store_n(&in_fast_, 0u, __ATOMIC_RELEASE);
  if (handled) work_.signal();
  return handled;
}

bool NvEvoIrq::fast_routine(void* context) {
  NvEvoIrq* self = static_cast<NvEvoIrq*>(context);
  const uint32_t pmc = self->bar0_.read32(kNvEvoPmcIntr);
  if (pmc == 0xffffffffu) [[unlikely]] return false;   // nothing answers: not this device's interrupt to claim
  return self->fast(pmc);
}

void NvEvoIrq::poll() {
  (void)fast(pmc_.display | pmc_.gpio_aux);
  (void)work_.pump();
}

void NvEvoIrq::deferred_routine(void* context) { static_cast<NvEvoIrq*>(context)->deferred(); }

void NvEvoIrq::deferred() {
  kernel::ScopedMutex guard(deferred_mutex_);
  NvEvoEvents ev;
  ev.vblank_heads = take(vblank_);
  ev.supervisor = static_cast<uint8_t>(take(supervisor_));
  const uint32_t flags = take(flags_);
  ev.vbios_release = (flags & kFlagVbiosRelease) != 0;
  ev.pvideo = (flags & kFlagPvideo) != 0;
  ev.device_lost = (flags & kFlagDeviceLost) != 0;
  ev.error_disp = take(error_disp_);
  for (uint32_t i = 0; i < 3; ++i) ev.awaken[i] = take(awaken_[i]);
  ev.gpio.rising = take(gpio_rising_);
  ev.gpio.falling = take(gpio_falling_);
  ev.aux.nibbles = take(aux_events_);
  const uint32_t head = __atomic_load_n(&head_, __ATOMIC_ACQUIRE);
  uint32_t tail = __atomic_load_n(&tail_, __ATOMIC_RELAXED);
  while (tail != head) {
    if (ev.exception_count < NvEvoEvents::kMaxExceptions) ev.exceptions[ev.exception_count++] = ring_[tail & (kRing - 1)];
    else ++ev.exceptions_dropped;
    ++tail;
  }
  __atomic_store_n(&tail_, tail, __ATOMIC_RELEASE);
  ev.exceptions_dropped += take(dropped_);
  if (ev.any()) sink_.on_display_events(ev);
}

}  // namespace hardware::nv_evo
