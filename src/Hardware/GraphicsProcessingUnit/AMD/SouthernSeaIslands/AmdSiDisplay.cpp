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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;
using amd_display::AmdDisplayField;
using amd_display::AmdDisplayReg;
using amd_display::AmdDisplayVersion;

namespace {

// 7.4 step 10: the wait after restoring VGA_HDP_CONTROL (EvergreenNorthernIslands.md 12.4 mc_resume step 5).
constexpr uint64_t kVgaRestoreDelayUs = 1000;
constexpr uint32_t kUpdateLockBit = 1;

}  // namespace

amd_display::AmdDisplayIdentity display_identity(const ChipInfo& info) {
  amd_display::AmdDisplayIdentity identity;
  identity.version = display_version(info);
  identity.family = static_cast<uint16_t>(info.generation == Generation::Gfx6 ? amd_display::AmdGpuFamily::Si
                                          : info.apu                           ? amd_display::AmdGpuFamily::Kv
                                                                               : amd_display::AmdGpuFamily::Ci);
  return identity;
}

AmdDisplayVersion display_version(const ChipInfo& info) {
  if (!has_display(info)) return AmdDisplayVersion::Unknown;
  if (info.dce_major == 6) return info.dce_minor == 4 ? AmdDisplayVersion::Dce64 : AmdDisplayVersion::Dce60;
  if (info.dce_minor == 1) return AmdDisplayVersion::Dce81;
  if (info.dce_minor == 3) return AmdDisplayVersion::Dce83;
  return AmdDisplayVersion::Dce80;   // DCE 8.2 (Bonaire) and 8.5 (Hawaii) share the DCE 8.0 tables
}

uint64_t AmdSiRegisterWindow::read(uint64_t offset, uint8_t bytes) {
  if (bytes != 4 || offset > kRegisterWindowBytes - 4 || (offset & 3) != 0) [[unlikely]] {
    return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * bytes)) - 1;
  }
  return access_.read(static_cast<uint32_t>(offset));
}

void AmdSiRegisterWindow::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (bytes != 4 || offset > kRegisterWindowBytes - 4 || (offset & 3) != 0) [[unlikely]] return;
  access_.write(static_cast<uint32_t>(offset), static_cast<uint32_t>(value));
}

AmdSiDisplay::AmdSiDisplay(AmdSiRegisterAccess& access, const ChipInfo& info)
    : access_(access),
      info_(info),
      window_(access),
      version_(display_version(info)),
      map_(window_, amd_display::amd_display_register_table(version_ == AmdDisplayVersion::Unknown ? AmdDisplayVersion::Dce60 : version_),
           amd_display::amd_display_default_segments(display_identity(info))) {
  crtcs_ = info.crtcs < kMaxCrtcs ? info.crtcs : kMaxCrtcs;
  ready_ = version_ != AmdDisplayVersion::Unknown && crtcs_ != 0 && resolve();
}

bool AmdSiDisplay::resolve() {
  const bool gfx7 = info_.generation == Generation::Gfx7;
  for (uint32_t i = 0; i < crtcs_; ++i) {
    uint64_t control = 0, blank = 0, status = 0, frames = 0, update = 0, flip = 0;
    if (!map_.offset(AmdDisplayReg::CrtcControl, i, &control) || !map_.offset(AmdDisplayReg::CrtcBlankControl, i, &blank) ||
        !map_.offset(AmdDisplayReg::CrtcStatus, i, &status) || !map_.offset(AmdDisplayReg::CrtcStatusFrameCount, i, &frames) ||
        !map_.offset(AmdDisplayReg::GrphUpdate, i, &update) || !map_.offset(AmdDisplayReg::GrphInterruptControl, i, &flip)) [[unlikely]] {
      return false;
    }
    const uint32_t block = kCrtcBlockOffsets[i];
    CrtcRegisters& r = crtc_[i];
    r.control = static_cast<uint32_t>(control);
    r.blank = static_cast<uint32_t>(blank);
    r.status = static_cast<uint32_t>(status);
    r.frame_count = static_cast<uint32_t>(frames);
    r.grph_update = static_cast<uint32_t>(update);
    r.grph_int_control = static_cast<uint32_t>(flip);
    r.grph_int_status = (gfx7 ? g7::kGrphIntStatus : g6::kGrphIntStatus) + block;
    r.int_mask = (gfx7 ? g7::kLbInterruptMask : g6::kIntMask) + block;
    r.vblank_status = (gfx7 ? g7::kLbVblankStatus : g6::kVblankStatus) + block;
    r.vline_status = (gfx7 ? g7::kLbVlineStatus : g6::kVlineStatus) + block;
    r.update_lock = kCrtcUpdateLock + block;
    r.master_update_lock = kCrtcMasterUpdateLock + block;
    r.master_update_mode = kCrtcMasterUpdateMode + block;
  }
  master_en_ = map_.field(AmdDisplayField::CrtcControl_CrtcMasterEn);
  blank_data_en_ = map_.field(AmdDisplayField::CrtcBlankControl_CrtcBlankDataEn);
  v_blank_ = map_.field(AmdDisplayField::CrtcStatus_CrtcVBlank);
  frame_count_field_ = map_.field(AmdDisplayField::CrtcStatusFrameCount_CrtcFrameCount);
  surface_update_pending_ = map_.field(AmdDisplayField::GrphUpdate_GrphSurfaceUpdatePending);
  grph_update_lock_ = map_.field(AmdDisplayField::GrphUpdate_GrphUpdateLock);
  return master_en_.bits != 0 && blank_data_en_.bits != 0 && v_blank_.bits != 0 && frame_count_field_.bits != 0 &&
         surface_update_pending_.bits != 0 && grph_update_lock_.bits != 0;
}

bool AmdSiDisplay::crtc_enabled(uint32_t crtc) {
  if (!ready_ || crtc >= crtcs_) [[unlikely]] return false;
  return master_en_.take(access_.read(crtc_[crtc].control)) != 0;
}

bool AmdSiDisplay::any_crtc_enabled() {
  bool any = false;
  for (uint32_t i = 0; i < crtcs_; ++i) any |= crtc_enabled(i);
  return any;
}

uint32_t AmdSiDisplay::frame_count(uint32_t crtc) { return frame_count_field_.take(access_.read(crtc_[crtc].frame_count)); }

void AmdSiDisplay::wait_for_vblank(uint32_t crtc) {
  if (!access_.wait(crtc_[crtc].status, v_blank_.mask(), v_blank_.mask())) timed_out();
}

void AmdSiDisplay::wait_for_frame(uint32_t crtc) {
  // "Wait until the frame counter changes" (1 µs polls, the 6.6 time-out).
  const uint32_t first = frame_count(crtc);
  for (uint32_t poll = 0; poll < kRegisterTimeoutPolls; ++poll) {
    if (frame_count(crtc) != first) return;
    access_.time().delay_us(1);
  }
  timed_out();
}

bool AmdSiDisplay::stop() {
  if (!ready_) [[unlikely]] return false;
  kernel::ScopedMutex guard(stop_lock_);
  if (stopped_) return true;   // stopped already (a reset inside a stop): the state saved first is the one to restore
  __atomic_store_n(&timeouts_, 0, __ATOMIC_RELEASE);
  // Step 1: the VGA state saved, VGA rendering off.
  saved_vga_render_ = access_.read(kVgaRenderControl);
  saved_vga_hdp_ = access_.read(g6::kVgaHdpControl);
  access_.write(kVgaRenderControl, 0);
  // Step 2: every enabled CRTC blanked at a vertical blank under CRTC_UPDATE_LOCK, then a frame waited.
  uint32_t enabled = 0, blanked = 0;
  for (uint32_t i = 0; i < crtcs_; ++i) {
    const CrtcRegisters& r = crtc_[i];
    if (master_en_.take(access_.read(r.control)) == 0) continue;
    enabled |= 1u << i;
    if (blank_data_en_.take(access_.read(r.blank)) != 0) continue;   // already blanked: left so, and left so on resume
    wait_for_vblank(i);
    access_.write(r.update_lock, kUpdateLockBit);
    (void)access_.update(r.blank, blank_data_en_.mask(), blank_data_en_.mask());
    access_.write(r.update_lock, 0);
    blanked |= 1u << i;
  }
  for (uint32_t i = 0; i < crtcs_; ++i) {
    if ((blanked >> i) & 1) wait_for_frame(i);
  }
  // Step 6: the surface and master update locks of the CRTCs that were on, so that nothing latches a new address while the MC is stopped.
  for (uint32_t i = 0; i < crtcs_; ++i) {
    if (((enabled >> i) & 1) == 0) continue;
    (void)access_.update(crtc_[i].grph_update, grph_update_lock_.mask(), grph_update_lock_.mask());
    (void)access_.update(crtc_[i].master_update_lock, kUpdateLockBit, kUpdateLockBit);
  }
  stopped_crtcs_ = enabled;
  blanked_crtcs_ = blanked;
  stopped_ = true;
  return true;
}

void AmdSiDisplay::resume() {
  if (!ready_) [[unlikely]] return;
  kernel::ScopedMutex guard(stop_lock_);
  if (!stopped_) return;
  // mc_resume step 2: master update mode cleared, the locks released, the pending surface update waited for.
  for (uint32_t i = 0; i < crtcs_; ++i) {
    if (((stopped_crtcs_ >> i) & 1) == 0) continue;
    const CrtcRegisters& r = crtc_[i];
    (void)access_.update(r.master_update_mode, kMasterUpdateModeMask, 0);
    (void)access_.update(r.grph_update, grph_update_lock_.mask(), 0);
    (void)access_.update(r.master_update_lock, kUpdateLockBit, 0);
    if (!access_.wait(r.grph_update, surface_update_pending_.mask(), 0)) timed_out();
  }
  // Step 4: unblank what stop() blanked, under CRTC_UPDATE_LOCK, and wait for a frame.
  for (uint32_t i = 0; i < crtcs_; ++i) {
    if (((blanked_crtcs_ >> i) & 1) == 0) continue;
    const CrtcRegisters& r = crtc_[i];
    access_.write(r.update_lock, kUpdateLockBit);
    (void)access_.update(r.blank, blank_data_en_.mask(), 0);
    access_.write(r.update_lock, 0);
  }
  for (uint32_t i = 0; i < crtcs_; ++i) {
    if ((blanked_crtcs_ >> i) & 1) wait_for_frame(i);
  }
  // Step 5: the VGA state back.
  access_.write(g6::kVgaHdpControl, saved_vga_hdp_);
  access_.time().delay_us(kVgaRestoreDelayUs);
  access_.write(kVgaRenderControl, saved_vga_render_);
  stopped_ = false;
  stopped_crtcs_ = blanked_crtcs_ = 0;
}

void AmdSiDisplay::disable_vga_renderer() {
  if (!ready_) [[unlikely]] return;
  (void)access_.update(kVgaRenderControl, kVgaRenderControl_VgaVstatusCntl.mask(), 0);
}

void AmdSiDisplay::mask_interrupts() {
  if (!ready_) [[unlikely]] return;
  kernel::ScopedMutex guard(interrupt_lock_);
  for (uint32_t i = 0; i < crtcs_; ++i) {
    access_.write(crtc_[i].int_mask, 0);
    access_.write(crtc_[i].grph_int_control, 0);
  }
}

bool AmdSiDisplay::stopped() const {
  kernel::ScopedMutex guard(stop_lock_);
  return stopped_;
}

uint32_t AmdSiDisplay::stopped_crtcs() const {
  kernel::ScopedMutex guard(stop_lock_);
  return stopped_crtcs_;
}

uint32_t AmdSiDisplay::blanked_crtcs() const {
  kernel::ScopedMutex guard(stop_lock_);
  return blanked_crtcs_;
}

uint32_t AmdSiDisplay::hpd_int_control(uint32_t pad) const { return g6::kDcHpd1IntControl + kHpdPadStride * pad; }
uint32_t AmdSiDisplay::hpd_int_status(uint32_t pad) const { return g6::kDcHpd1IntStatus + kHpdPadStride * pad; }

bool AmdSiDisplay::set_vblank_interrupt(uint32_t crtc, bool on) {
  if (!ready_ || crtc >= crtcs_) [[unlikely]] return false;
  constexpr uint32_t bit = g6::kIntMask_VblankIntMask.mask();
  static_assert(bit == g7::kLbInterruptMask_VblankInterruptMask.mask(), "the same bit on both generations");
  kernel::ScopedMutex guard(interrupt_lock_);
  (void)access_.update(crtc_[crtc].int_mask, bit, on ? bit : 0);
  return true;
}

bool AmdSiDisplay::set_vline_interrupt(uint32_t crtc, bool on) {
  if (!ready_ || crtc >= crtcs_) [[unlikely]] return false;
  constexpr uint32_t bit = g6::kIntMask_VlineIntMask.mask();
  static_assert(bit == g7::kLbInterruptMask_VlineInterruptMask.mask(), "the same bit on both generations");
  kernel::ScopedMutex guard(interrupt_lock_);
  (void)access_.update(crtc_[crtc].int_mask, bit, on ? bit : 0);
  return true;
}

bool AmdSiDisplay::set_pageflip_interrupt(uint32_t crtc, bool on) {
  if (!ready_ || crtc >= crtcs_) [[unlikely]] return false;
  constexpr uint32_t bit = g6::kGrphIntControl_GrphPflipIntMask.mask();
  kernel::ScopedMutex guard(interrupt_lock_);
  (void)access_.update(crtc_[crtc].grph_int_control, bit, on ? bit : 0);
  return true;
}

bool AmdSiDisplay::hotplug_sense(uint32_t pad) {
  if (!ready_ || pad >= kHpdPadCount) [[unlikely]] return false;
  return g6::kDcHpd6IntStatus_DcHpdxSense.take(access_.read(hpd_int_status(pad))) != 0;
}

bool AmdSiDisplay::set_hotplug_interrupt(uint32_t pad, bool on, bool rx) {
  if (!ready_ || pad >= kHpdPadCount) [[unlikely]] return false;
  constexpr uint32_t en = g6::kDcHpd6IntControl_DcHpdxIntEn.mask(), rx_en = g6::kDcHpd6IntControl_DcHpdxRxIntEn.mask();
  constexpr uint32_t polarity = g6::kDcHpd6IntControl_DcHpdxIntPolarity.mask();
  kernel::ScopedMutex guard(interrupt_lock_);
  // A connected pad interrupts on the falling edge (polarity 0), a disconnected one on the rising edge (polarity 1).
  const uint32_t edge = hotplug_sense(pad) ? 0 : polarity;
  const uint32_t value = (on ? en : 0) | (on && rx ? rx_en : 0) | (on ? edge : 0);
  (void)access_.update(hpd_int_control(pad), en | rx_en | (on ? polarity : 0), value);
  return true;
}

bool AmdSiDisplay::handle_interrupt(const IhEvent& event) {
  if (!ready_) [[unlikely]] return false;
  const bool crtc_source = event.source == IhSource::VerticalBlank || event.source == IhSource::VerticalLine || event.source == IhSource::PageFlip;
  const bool pad_source = event.source == IhSource::Hotplug || event.source == IhSource::HotplugRx;
  if (!crtc_source && !pad_source) return false;
  if ((crtc_source && event.crtc >= crtcs_) || (pad_source && event.pad >= kHpdPadCount)) [[unlikely]] return false;
  kernel::ScopedMutex guard(interrupt_lock_);
  switch (event.source) {
    case IhSource::VerticalBlank:
      access_.write(crtc_[event.crtc].vblank_status, g6::kVblankStatus_VblankAck.mask());
      __atomic_fetch_add(&vblank_[event.crtc], 1, __ATOMIC_ACQ_REL);
      break;
    case IhSource::VerticalLine:
      access_.write(crtc_[event.crtc].vline_status, g6::kVlineStatus_VlineAck.mask());
      __atomic_fetch_add(&vline_[event.crtc], 1, __ATOMIC_ACQ_REL);
      break;
    case IhSource::PageFlip:
      access_.write(crtc_[event.crtc].grph_int_status, g6::kGrphIntStatus_GrphPflipIntClear.mask());
      __atomic_fetch_add(&pageflip_[event.crtc], 1, __ATOMIC_ACQ_REL);
      break;
    case IhSource::Hotplug: {
      constexpr uint32_t ack = g6::kDcHpd6IntControl_DcHpdxIntAck.mask(), polarity = g6::kDcHpd6IntControl_DcHpdxIntPolarity.mask();
      (void)access_.update(hpd_int_control(event.pad), ack, ack);
      // Re-armed for the next change: polarity 0 while connected, 1 while disconnected.
      const uint32_t edge = hotplug_sense(event.pad) ? 0 : polarity;
      (void)access_.update(hpd_int_control(event.pad), polarity, edge);
      __atomic_fetch_add(&hotplug_[event.pad], 1, __ATOMIC_ACQ_REL);
      break;
    }
    case IhSource::HotplugRx: {
      constexpr uint32_t ack = g6::kDcHpd6IntControl_DcHpdxRxIntAck.mask();
      (void)access_.update(hpd_int_control(event.pad), ack, ack);
      __atomic_fetch_add(&hotplug_rx_[event.pad], 1, __ATOMIC_ACQ_REL);
      break;
    }
    default:
      break;
  }
  return true;
}

DisplayInterruptCounts AmdSiDisplay::counts() const {
  DisplayInterruptCounts out;
  for (uint32_t i = 0; i < kMaxCrtcs; ++i) {
    out.vblank[i] = __atomic_load_n(&vblank_[i], __ATOMIC_ACQUIRE);
    out.vline[i] = __atomic_load_n(&vline_[i], __ATOMIC_ACQUIRE);
    out.pageflip[i] = __atomic_load_n(&pageflip_[i], __ATOMIC_ACQUIRE);
  }
  for (uint32_t i = 0; i < kHpdPadCount; ++i) {
    out.hotplug[i] = __atomic_load_n(&hotplug_[i], __ATOMIC_ACQUIRE);
    out.hotplug_rx[i] = __atomic_load_n(&hotplug_rx_[i], __ATOMIC_ACQUIRE);
  }
  return out;
}

}  // namespace hardware::amd_si
