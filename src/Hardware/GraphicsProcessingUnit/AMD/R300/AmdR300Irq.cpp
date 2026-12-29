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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300KernelRegisters.hpp"

namespace hardware::amd_r300 {

// The offsets used here are the companion's (the generated header).
static_assert(irq_reg::kGenIntCntl == kreg::common::kGenIntCntl);
static_assert(irq_reg::kDxModeIntMask == kreg::rs600::kDxmodeIntMask);
static_assert(irq_reg::kDispInterruptStatus == kreg::rs600::kDispInterruptStatus);
static_assert(irq_reg::kD1ModeVblankStatus == kreg::rs600::kD1modeVblankStatus);
static_assert(irq_reg::kDcHpd1IntControl == kreg::rs600::kDcHotPlugDetect1IntControl);
static_assert(irq_reg::kHdmi0AudioPacketControl == kreg::rs600::kHdmi0AudioPacketControl);

using amd_radeon::IrqSource;
using amd_radeon::irq_bit;

// ---------------------------------------------------------------------------------------------------------------- SharedControl

void SharedControl::capture(AmdR300Access& access) {
  __atomic_store_n(&shadow_, access.read_direct(reg_) & ~strobe_, __ATOMIC_RELEASE);
}

void SharedControl::strobe_from_interrupt(AmdR300Access& access) {
  __atomic_fetch_add(&generation_, 1u, __ATOMIC_SEQ_CST);   // odd: a write is in flight
  const uint32_t value = __atomic_load_n(&shadow_, __ATOMIC_SEQ_CST);
  access.write_direct(reg_, value | strobe_);
  __atomic_fetch_add(&generation_, 1u, __ATOMIC_SEQ_CST);
}

void SharedControl::update(AmdR300Access& access, uint32_t mask, uint32_t value, uint32_t strobe) {
  const uint32_t next = (__atomic_load_n(&shadow_, __ATOMIC_ACQUIRE) & ~mask) | (value & mask & ~strobe_);
  __atomic_store_n(&shadow_, next, __ATOMIC_SEQ_CST);
  // A handler that loaded the old shadow raised the generation before its load, so it is seen here (odd, or changed) and the write is
  // repeated after it; a handler that starts later loads the new shadow.
  for (;;) {
    const uint32_t before = __atomic_load_n(&generation_, __ATOMIC_SEQ_CST);
    access.write_direct(reg_, next | (strobe & strobe_));
    uint32_t after = __atomic_load_n(&generation_, __ATOMIC_SEQ_CST);
    while ((after & 1u) != 0) after = __atomic_load_n(&generation_, __ATOMIC_SEQ_CST);   // a handler is writing on another core
    if (after == before && (before & 1u) == 0) return;
    strobe = 0;   // the strobe went out once; the repeat restores the other bits only
  }
}

// ------------------------------------------------------------------------------------------------------------------ AmdR300Irq

AmdR300Irq::AmdR300Irq(AmdR300Access& access)
    : access_(access),
      avivo_(access.chip().avivo_interrupts()),
      hdmi_(access.chip().has_hdmi_block()),
      hpd_{SharedControl(irq_reg::kDcHpd1IntControl, irq_reg::kHpdAck), SharedControl(irq_reg::kDcHpd2IntControl, irq_reg::kHpdAck)},
      hdmi_control_(irq_reg::kHdmi0AudioPacketControl, irq_reg::kHdmiAudioAck) {}

void AmdR300Irq::capture_controls() {
  if (!avivo_) return;
  kernel::ScopedMutex guard(control_lock_);
  hpd_[0].capture(access_);
  hpd_[1].capture(access_);
  if (hdmi_) hdmi_control_.capture(access_);
}

uint64_t AmdR300Irq::supported_sources() const {
  uint64_t bits = irq_bit(amd_radeon::irq_ring(amd_radeon::RingIndex::Gfx));
  for (uint32_t i = 0; i < 2; ++i) {
    bits |= irq_bit(amd_radeon::irq_vblank(i)) | irq_bit(amd_radeon::irq_pflip(i)) | irq_bit(amd_radeon::irq_hpd(i));
  }
  if (avivo_ && hdmi_) bits |= irq_bit(amd_radeon::irq_afmt(0));
  return bits;
}

void AmdR300Irq::set_enables(uint64_t enabled) {
  const bool sw = (enabled & irq_bit(amd_radeon::irq_ring(amd_radeon::RingIndex::Gfx))) != 0;
  bool crtc[2], hpd[2];
  for (uint32_t i = 0; i < 2; ++i) {
    crtc[i] = (enabled & (irq_bit(amd_radeon::irq_vblank(i)) | irq_bit(amd_radeon::irq_pflip(i)))) != 0;
    hpd[i] = (enabled & irq_bit(amd_radeon::irq_hpd(i))) != 0;
  }
  if (!avivo_) {
    // 14.1: the enable bits, then a read back to post the write.
    const uint32_t cntl = (sw ? irq_reg::kSwInt : 0) | (crtc[0] ? irq_reg::kCrtc1Vblank : 0) | (crtc[1] ? irq_reg::kCrtc2Vblank : 0) |
                          (hpd[0] ? irq_reg::kFp1Detect : 0) | (hpd[1] ? irq_reg::kFp2Detect : 0);
    __atomic_store_n(&gen_int_cntl_, cntl, __ATOMIC_RELEASE);
    access_.write(irq_reg::kGenIntCntl, cntl);
    (void)access_.read(irq_reg::kGenIntCntl);
    return;
  }
  // 14.2: GEN_INT_CNTL (software interrupt only), DxMODE_INT_MASK, the hot-plug enables and the HDMI enable, then the read back.
  const uint32_t cntl = sw ? irq_reg::kSwInt : 0;
  const uint32_t mode_mask = (crtc[0] ? irq_reg::kD1VblankEnable : 0) | (crtc[1] ? irq_reg::kD2VblankEnable : 0);
  __atomic_store_n(&gen_int_cntl_, cntl, __ATOMIC_RELEASE);
  access_.write(irq_reg::kGenIntCntl, cntl);
  access_.write(irq_reg::kDxModeIntMask, mode_mask);
  {
    kernel::ScopedMutex guard(control_lock_);
    for (uint32_t i = 0; i < 2; ++i) hpd_[i].update(access_, irq_reg::kHpdEnable, hpd[i] ? irq_reg::kHpdEnable : 0);
    if (hdmi_) {
      const bool audio = (enabled & irq_bit(amd_radeon::irq_afmt(0))) != 0;
      hdmi_control_.update(access_, irq_reg::kHdmiAudioIntEnable, audio ? irq_reg::kHdmiAudioIntEnable : 0);
    }
  }
  (void)access_.read(irq_reg::kGenIntCntl);
}

bool AmdR300Irq::update_hdmi_packet_control(uint32_t mask, uint32_t value) {
  if (!hdmi_) [[unlikely]] return false;
  const uint32_t owned = mask & ~(irq_reg::kHdmiAudioIntEnable | irq_reg::kHdmiAudioAck);
  kernel::ScopedMutex guard(control_lock_);
  hdmi_control_.update(access_, owned, value);
  return true;
}

void AmdR300Irq::clear_all() {
  if (avivo_) {
    avivo_disable();
  } else {
    legacy_disable();
  }
}

void AmdR300Irq::legacy_disable() {
  // 14.1: GEN_INT_CNTL = 0, 1 ms, then the handled bits that are pending written back.
  __atomic_store_n(&gen_int_cntl_, 0u, __ATOMIC_RELEASE);
  access_.write(irq_reg::kGenIntCntl, 0);
  access_.time().delay_us(kDisableSettleUs);
  const uint32_t status = access_.read(irq_reg::kGenIntStatus);
  if (status == 0xFFFFFFFFu) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    return;
  }
  access_.write(irq_reg::kGenIntStatus, status & irq_reg::kLegacyHandled);
}

void AmdR300Irq::avivo_disable() {
  // 14.2: the HDMI enable off, GEN_INT_CNTL and DxMODE_INT_MASK 0, 1 ms, one acknowledge pass. The hot-plug enables stay.
  if (hdmi_) {
    kernel::ScopedMutex guard(control_lock_);
    hdmi_control_.update(access_, irq_reg::kHdmiAudioIntEnable, 0);
  }
  __atomic_store_n(&gen_int_cntl_, 0u, __ATOMIC_RELEASE);
  access_.write(irq_reg::kGenIntCntl, 0);
  access_.write(irq_reg::kDxModeIntMask, 0);
  access_.time().delay_us(kDisableSettleUs);
  (void)avivo_acknowledge(false);
}

AmdR300Irq::Pass AmdR300Irq::avivo_acknowledge(bool from_interrupt) {
  Pass pass;
  pass.gen = access_.read_direct(irq_reg::kGenIntStatus);
  if (pass.gen == 0xFFFFFFFFu) [[unlikely]] return pass;   // the caller treats it as a lost device
  if ((pass.gen & irq_reg::kAvivoDisplayInt) != 0) {
    pass.disp = access_.read_direct(irq_reg::kDispInterruptStatus) & irq_reg::kDispHandled;
    if ((pass.disp & irq_reg::kDispD1Vblank) != 0) access_.write_direct(irq_reg::kD1ModeVblankStatus, irq_reg::kVblankAck);
    if ((pass.disp & irq_reg::kDispD2Vblank) != 0) access_.write_direct(irq_reg::kD2ModeVblankStatus, irq_reg::kVblankAck);
    for (uint32_t pin = 0; pin < 2; ++pin) {
      if ((pass.disp & (pin == 0 ? irq_reg::kDispHpd1 : irq_reg::kDispHpd2)) == 0) continue;
      if (from_interrupt) {
        hpd_[pin].strobe_from_interrupt(access_);
      } else {
        kernel::ScopedMutex guard(control_lock_);
        hpd_[pin].update(access_, 0, 0, irq_reg::kHpdAck);
      }
    }
  }
  if (hdmi_) {
    pass.hdmi = access_.read_direct(irq_reg::kHdmi0Status) & irq_reg::kHdmiAudioTrigger;
    if (pass.hdmi != 0) {
      if (from_interrupt) {
        hdmi_control_.strobe_from_interrupt(access_);
      } else {
        kernel::ScopedMutex guard(control_lock_);
        hdmi_control_.update(access_, 0, 0, irq_reg::kHdmiAudioAck);
      }
    }
  }
  if (pass.gen != 0) access_.write_direct(irq_reg::kGenIntStatus, pass.gen);
  return pass;
}

bool AmdR300Irq::service(IrqRun* out) {
  IrqRun run;
  __atomic_fetch_add(&runs_, 1u, __ATOMIC_RELAXED);
  for (uint32_t pass_index = 0; pass_index < kMaxPasses; ++pass_index) {
    uint32_t sw = 0, vblank = 0, hotplug = 0;
    bool audio = false;
    if (!avivo_) {
      // 14.1 steps 1-3.
      const uint32_t status = access_.read_direct(irq_reg::kGenIntStatus);
      if (status == 0xFFFFFFFFu) [[unlikely]] {
        run.device_lost = true;
        break;
      }
      if (status != 0) access_.write_direct(irq_reg::kGenIntStatus, status);
      const uint32_t handled = status & irq_reg::kLegacyHandled;
      if (handled == 0) break;
      sw = handled & irq_reg::kSwInt;
      vblank = ((handled & irq_reg::kCrtc1Vblank) != 0 ? 1u : 0u) | ((handled & irq_reg::kCrtc2Vblank) != 0 ? 2u : 0u);
      hotplug = ((handled & irq_reg::kFp1Detect) != 0 ? 1u : 0u) | ((handled & irq_reg::kFp2Detect) != 0 ? 2u : 0u);
    } else {
      // 14.2 steps 1-4.
      const Pass pass = avivo_acknowledge(true);
      if (pass.gen == 0xFFFFFFFFu) [[unlikely]] {
        run.device_lost = true;
        break;
      }
      sw = pass.gen & irq_reg::kSwInt;
      if (sw == 0 && pass.disp == 0 && pass.hdmi == 0) break;
      vblank = ((pass.disp & irq_reg::kDispD1Vblank) != 0 ? 1u : 0u) | ((pass.disp & irq_reg::kDispD2Vblank) != 0 ? 2u : 0u);
      hotplug = ((pass.disp & irq_reg::kDispHpd1) != 0 ? 1u : 0u) | ((pass.disp & irq_reg::kDispHpd2) != 0 ? 2u : 0u);
      audio = pass.hdmi != 0;
    }
    run.ours = true;
    run.fence |= sw != 0;
    run.vblank_crtcs |= vblank;
    run.hotplug_pins |= hotplug;
    run.audio |= audio;
    ++run.passes;
    if (pass_index + 1 == kMaxPasses) [[unlikely]] __atomic_fetch_add(&storms_, 1u, __ATOMIC_RELAXED);
  }
  if (run.device_lost) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    run.ours = true;   // nothing else can be learned from it; claiming it keeps a dead device from being reported as unhandled forever
  }
  deliver(run);
  // 14: with MSI the chip sends no further message until it is re-armed, at the end of every run.
  if (msi() && !run.device_lost) msi_rearm();
  if (out) *out = run;
  return run.ours;
}

void AmdR300Irq::deliver(const IrqRun& run) {
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    if ((run.vblank_crtcs & (1u << crtc)) != 0) __atomic_fetch_add(&vblanks_[crtc], 1u, __ATOMIC_RELEASE);
  }
  if (run.vblank_crtcs != 0) __atomic_fetch_or(&pending_vblanks_, run.vblank_crtcs, __ATOMIC_RELEASE);
  amd_radeon::AmdRadeonIrq* common = __atomic_load_n(&common_, __ATOMIC_ACQUIRE);
  if (common) {
    for (uint32_t pin = 0; pin < 2; ++pin) {
      if ((run.hotplug_pins & (1u << pin)) != 0) common->note_hotplug(pin);
    }
    if (run.audio) common->note_audio_format(0);
  }
  if (run.fence) {
    __atomic_fetch_add(&fences_, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&pending_fence_, true, __ATOMIC_RELEASE);
    driver::DeferredWork* work = __atomic_load_n(&fence_work_, __ATOMIC_ACQUIRE);
    if (work) work->signal();
  }
}

void AmdR300Irq::msi_rearm() {
  switch (access_.chip().msi_rearm()) {
    case AmdR300Chip::MsiRearm::AicCntl: {
      // RS400/RS480: AIC_CNTL with bit 3 cleared, then set.
      const uint32_t value = access_.read_direct(irq_reg::kAicCntl);
      access_.write_direct(irq_reg::kAicCntl, value & ~irq_reg::kRs400MsiRearm);
      access_.write_direct(irq_reg::kAicCntl, value | irq_reg::kRs400MsiRearm);
      return;
    }
    case AmdR300Chip::MsiRearm::BusCntl: {
      // RS600/RS690/RS740: BUS_CNTL with bit 20 cleared, then set.
      const uint32_t value = access_.read_direct(irq_reg::kBusCntl);
      access_.write_direct(irq_reg::kBusCntl, value & ~irq_reg::kRs600MsiRearm);
      access_.write_direct(irq_reg::kBusCntl, value | irq_reg::kRs600MsiRearm);
      return;
    }
    case AmdR300Chip::MsiRearm::MsiRearmEn:
      access_.write_direct(irq_reg::kMsiRearmEn, irq_reg::kRv370MsiRearmEn);
      return;
  }
}

bool AmdR300Irq::hpd_sense(uint32_t pin, bool* connected) {
  if (pin >= 2) [[unlikely]] return false;
  if (!avivo_) {
    *connected = (access_.read(pin == 0 ? irq_reg::kFpGenCntl : irq_reg::kFp2GenCntl) & irq_reg::kFpDetectSense) != 0;
  } else {
    *connected = (access_.read(pin == 0 ? irq_reg::kDcHpd1IntStatus : irq_reg::kDcHpd2IntStatus) & irq_reg::kHpdSense) != 0;
  }
  return true;
}

bool AmdR300Irq::hpd_arm(uint32_t pin, bool* connected_out) {
  bool connected = false;
  if (!hpd_sense(pin, &connected)) [[unlikely]] return false;
  if (connected_out) *connected_out = connected;
  if (!avivo_) {
    // Bit 9 set interrupts on connect: set it while disconnected, clear it while connected.
    (void)access_.update(pin == 0 ? irq_reg::kFpGenCntl : irq_reg::kFp2GenCntl, irq_reg::kFpDetectIntPolarity,
                         connected ? 0 : irq_reg::kFpDetectIntPolarity);
    return true;
  }
  // AVIVO polarity bit 8 follows the same rule (set: the next interrupt is a connect).
  {
    kernel::ScopedMutex guard(control_lock_);
    hpd_[pin].update(access_, irq_reg::kHpdPolarity, connected ? 0 : irq_reg::kHpdPolarity);
  }
  access_.set_bits(pin == 0 ? irq_reg::kDcHpd1Control : irq_reg::kDcHpd2Control, irq_reg::kHpdPadEnable);
  return true;
}

}  // namespace hardware::amd_r300
