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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

namespace hardware::intel_gen4 {

IntelGen4Interrupts::IntelGen4Interrupts(IntelGen4Mmio& mmio, Group group, bool mobile)
    : mmio_(mmio), group_(group), mobile_(mobile), video_(features(group, mobile).video_ring) {}

uint32_t IntelGen4Interrupts::emr_value() const { return is_gen4(group_) ? kEmr965 : kEmrG4x; }

uint32_t IntelGen4Interrupts::user_bit(Engine engine) const {
  if (engine == Engine::Video && !video_) return 0;
  if (group_ == Group::Ironlake) return engine == Engine::Render ? reg::kGtRenderUser : reg::kGtVideoUser;
  return engine == Engine::Render ? reg::kIrqRenderUser : reg::kIrqVideoUser;
}

uint32_t IntelGen4Interrupts::engine_user_bits() const { return user_bit(Engine::Render) | user_bit(Engine::Video); }

MemStatus IntelGen4Interrupts::reset() {
  kernel::ScopedMutex lock(mutex_);
  __atomic_store_n(&enabled_, false, __ATOMIC_RELEASE);
  if (group_ == Group::Ironlake) {
    mmio_.write32(reg::kDeImr, kAllOnes);
    mmio_.write32(reg::kGtImr, kAllOnes);
    mmio_.write32(reg::kDeIer, 0);
    mmio_.write32(reg::kGtIer, 0);
    for (uint32_t round = 0; round < 2; ++round) {
      mmio_.write32(reg::kDeIir, kAllOnes);
      mmio_.posting_read(reg::kDeIir);
      mmio_.write32(reg::kGtIir, kAllOnes);
      mmio_.posting_read(reg::kGtIir);
    }
    mmio_.write32(reg::kRenderHwstam, kAllOnes);
    if (mmio_.read32(reg::kDeIer) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  } else {
    mmio_.write32(reg::kRenderHwstam, kAllOnes);
    mmio_.write32(reg::kImr, kAllOnes);
    mmio_.posting_read(reg::kImr);
    mmio_.write32(reg::kIer, 0);
    for (uint32_t round = 0; round < 2; ++round) {
      mmio_.write32(reg::kIir, kAllOnes);
      mmio_.posting_read(reg::kIir);
    }
    mmio_.write32(reg::kEmr, kAllOnes);
    for (uint32_t round = 0; round < 2; ++round) mmio_.write32(reg::kEir, kAllOnes);
    if (mmio_.read32(reg::kIer) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  }
  __atomic_store_n(&emr_, kAllOnes, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

MemStatus IntelGen4Interrupts::enable(uint32_t display_bits, IIntelGen4DisplayInterrupts* display) {
  const uint32_t own = group_ == Group::Ironlake ? (reg::kDeMasterEnable | reg::kDePcuEvent | reg::kDeGseEvent)
                                                 : (engine_user_bits() | reg::kIrqMasterError | reg::kIrqPipeControlNotify);
  if ((display_bits & own) != 0 || (display_bits != 0 && display == nullptr)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  display_bits_ = display_bits;
  __atomic_store_n(&display_, display, __ATOMIC_RELEASE);
  uint32_t waiting = 0;
  if (waiters_[0] != 0) waiting |= user_bit(Engine::Render);
  if (waiters_[1] != 0) waiting |= user_bit(Engine::Video);
  if (group_ == Group::Ironlake) {
    mmio_.write32(reg::kGtImr, ~waiting);
    mmio_.write32(reg::kGtIer, engine_user_bits());
    const uint32_t de = display_bits | (mobile_ ? reg::kDePcuEvent : 0u);
    mmio_.write32(reg::kDeImr, ~de_unmasked());
    mmio_.write32(reg::kDeIer, de);
    mmio_.write32(reg::kDeIer, de | reg::kDeMasterEnable);
    if (mmio_.read32(reg::kDeIer) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  } else {
    const uint32_t emr = emr_value();
    mmio_.write32(reg::kEmr, emr);
    __atomic_store_n(&emr_, emr, __ATOMIC_RELEASE);
    uint32_t iir = mmio_.read32(reg::kIir);
    if (iir == kAllOnes) [[unlikely]] return MemStatus::Dead;
    stale_identity_ = iir != 0;
    for (uint32_t round = 0; round < 2 && iir != 0; ++round) {   // step 2 found an event left over: clear it as the reset does
      mmio_.write32(reg::kIir, iir);
      iir = mmio_.read32(reg::kIir);
    }
    mmio_.write32(reg::kIer, engine_user_bits() | reg::kIrqMasterError | display_bits);
    mmio_.write32(reg::kImr, ~(display_bits | reg::kIrqMasterError | waiting));
    mmio_.posting_read(reg::kImr);
  }
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

bool IntelGen4Interrupts::handle(InterruptEvents* events) {
  *events = InterruptEvents{};
  return group_ == Group::Ironlake ? handle_ironlake(events) : handle_i9xx(events);
}

bool IntelGen4Interrupts::handle_i9xx(InterruptEvents* e) {
  IIntelGen4DisplayInterrupts* display = __atomic_load_n(&display_, __ATOMIC_ACQUIRE);
  for (uint32_t round = 0; round < kMaxRounds; ++round) {
    const uint32_t iir = mmio_.read32(reg::kIir);
    ++e->rounds;
    if (iir == kAllOnes) [[unlikely]] {
      e->dead = true;
      e->ours = false;
      return false;
    }
    if (iir == 0) break;   // nothing (more) pending: on the first round the interrupt was another device's
    e->ours = true;
    if ((iir & reg::kIrqMasterError) != 0) {
      e->error = true;
      const uint32_t eir = mmio_.read32(reg::kEir);
      e->eir |= eir;
      mmio_.write32(reg::kEir, eir);
      const uint32_t stuck = mmio_.read32(reg::kEir);
      if (stuck != 0) {
        // IIR bit 15 is an edge of the OR of the unmasked EIR bits: mask the level errors so that a later error makes a new edge.
        const uint32_t previous = __atomic_load_n(&emr_, __ATOMIC_ACQUIRE);
        mmio_.write32(reg::kEmr, kAllOnes);
        mmio_.write32(reg::kEmr, previous | stuck);
        __atomic_store_n(&emr_, previous | stuck, __ATOMIC_RELEASE);
        e->stuck |= stuck;
      }
      if ((eir & page_table_bit()) != 0) {
        e->page_table_error = true;
        e->pgtbl_er = mmio_.read32(reg::kPgtblEr);
      }
    }
    const uint32_t shown = iir & display_bits_;
    if (shown != 0 && display != nullptr) {
      display->service(shown);
      e->display |= shown;
    }
    mmio_.write32(reg::kIir, iir);
    e->render_user |= (iir & reg::kIrqRenderUser) != 0;
    e->video_user |= video_ && (iir & reg::kIrqVideoUser) != 0;
    e->pipe_control_notify |= (iir & reg::kIrqPipeControlNotify) != 0;
  }
  return e->ours;
}

bool IntelGen4Interrupts::handle_ironlake(InterruptEvents* e) {
  IIntelGen4DisplayInterrupts* display = __atomic_load_n(&display_, __ATOMIC_ACQUIRE);
  const uint32_t deier = mmio_.read32(reg::kDeIer);
  if (deier == kAllOnes) [[unlikely]] {
    e->dead = true;
    return false;
  }
  mmio_.write32(reg::kDeIer, deier & ~reg::kDeMasterEnable);   // step 1: no further interrupts while handling
  mmio_.posting_read(reg::kDeIer);
  for (uint32_t round = 0; round < kMaxRounds; ++round) {
    ++e->rounds;
    const uint32_t gt = mmio_.read32(reg::kGtIir);
    if (gt != 0) {
      mmio_.write32(reg::kGtIir, gt);
      e->ours = true;
      e->render_user |= (gt & reg::kGtRenderUser) != 0;
      e->video_user |= (gt & reg::kGtVideoUser) != 0;
      e->pipe_control_notify |= (gt & reg::kGtPipeControlNotify) != 0;
    }
    const uint32_t de = mmio_.read32(reg::kDeIir);
    if (de != 0) {
      mmio_.write32(reg::kDeIir, de);
      e->ours = true;
      e->pcu_event |= (de & reg::kDePcuEvent) != 0;
      e->gse_event |= (de & reg::kDeGseEvent) != 0;
      const uint32_t shown = de & display_bits_;
      if (shown != 0 && display != nullptr) {
        display->service(shown);
        e->display |= shown;
      }
    }
    if (gt == 0 && de == 0) break;
  }
  mmio_.write32(reg::kDeIer, deier);   // step 4
  return e->ours;
}

void IntelGen4Interrupts::write_user_mask() {
  uint32_t waiting = 0;
  if (waiters_[0] != 0) waiting |= user_bit(Engine::Render);
  if (waiters_[1] != 0) waiting |= user_bit(Engine::Video);
  if (!__atomic_load_n(&enabled_, __ATOMIC_ACQUIRE)) return;   // masked as a whole: enable() applies the count
  if (group_ == Group::Ironlake) {
    mmio_.write32(reg::kGtImr, ~waiting);
    mmio_.posting_read(reg::kGtImr);
  } else {
    mmio_.write32(reg::kImr, ~(display_bits_ | reg::kIrqMasterError | waiting));
    mmio_.posting_read(reg::kImr);
  }
}

uint32_t IntelGen4Interrupts::de_unmasked() const {
  return display_bits_ | (mobile_ && pcu_unmasked_ ? reg::kDePcuEvent : 0u);
}

MemStatus IntelGen4Interrupts::set_pcu_event(bool unmasked) {
  if (group_ != Group::Ironlake || !mobile_) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  pcu_unmasked_ = unmasked;
  if (!__atomic_load_n(&enabled_, __ATOMIC_ACQUIRE)) return MemStatus::Ok;   // everything masked: enable() applies it
  mmio_.write32(reg::kDeImr, ~de_unmasked());
  if (mmio_.read32(reg::kDeImr) == kAllOnes && unmasked) [[unlikely]] return MemStatus::Dead;   // (posting read)
  return MemStatus::Ok;
}

bool IntelGen4Interrupts::pcu_event_unmasked() const {
  kernel::ScopedMutex lock(mutex_);
  return pcu_unmasked_;
}

MemStatus IntelGen4Interrupts::add_waiter(Engine engine) {
  if (user_bit(engine) == 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiters_[engine == Engine::Render ? 0 : 1];
  if (count++ == 0) write_user_mask();
  return MemStatus::Ok;
}

MemStatus IntelGen4Interrupts::remove_waiter(Engine engine) {
  if (user_bit(engine) == 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t& count = waiters_[engine == Engine::Render ? 0 : 1];
  if (count == 0) [[unlikely]] return MemStatus::BadArgument;
  if (--count == 0) write_user_mask();
  return MemStatus::Ok;
}

uint32_t IntelGen4Interrupts::waiters(Engine engine) const {
  kernel::ScopedMutex lock(mutex_);
  return waiters_[engine == Engine::Render ? 0 : 1];
}

void IntelGen4Interrupts::mask_stuck_errors(uint32_t stuck) {
  if (stuck == 0) return;
  const uint32_t emr = __atomic_load_n(&emr_, __ATOMIC_ACQUIRE) | stuck;
  mmio_.write32(reg::kEmr, emr);
  __atomic_store_n(&emr_, emr, __ATOMIC_RELEASE);
  // Acknowledge the master-error identity the stuck bits raised (15.1). Ironlake has no 0x20A4 IIR: its master error is GTIIR bit 3.
  if (group_ == Group::Ironlake) mmio_.write32(reg::kGtIir, reg::kGtMasterError);
  else mmio_.write32(reg::kIir, reg::kIrqMasterError);
}

}  // namespace hardware::intel_gen4
