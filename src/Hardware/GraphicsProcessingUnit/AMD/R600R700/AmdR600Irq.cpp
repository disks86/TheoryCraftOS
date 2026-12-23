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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

using amd_radeon::IrqSource;
using amd_radeon::RingIndex;
namespace wb = amd_radeon::writeback;

constexpr uint32_t kCrtcCount = 2;
constexpr uint32_t kHdmiBlocks = 2;
// Per-CRTC status registers (14.2): occurred in bit 0, acknowledge in bit 4 (vertical blank and line), clear in bit 8 (flip).
constexpr uint32_t kVblankStatus[kCrtcCount] = {r6::kD1modeVblankStatus, r6::kD2modeVblankStatus};
constexpr uint32_t kVlineStatus[kCrtcCount] = {r6::kD1modeVlineStatus, r6::kD2modeVlineStatus};
constexpr uint32_t kGrphStatus[kCrtcCount] = {r6::kD1grphInterruptStatus, r6::kD2grphInterruptStatus};
constexpr uint32_t kGrphControl[kCrtcCount] = {r6::kD1grphInterruptControl, r6::kD2grphInterruptControl};
constexpr uint32_t kOccurred = 1u << 0, kModeAck = 1u << 4, kPflipClear = 1u << 8, kPflipMask = 1u << 0;
constexpr uint32_t kVblankMask[kCrtcCount] = {1u << 0, 1u << 8};   // DxMODE_INT_MASK
// HDMI block registers: STATUS at +4 (format change pending in bit 29), AUDIO_PACKET_CONTROL at +8 (enable bit 28, ack bit 29).
constexpr uint32_t kHdmiStatus = 4, kHdmiPacketControl = 8;
constexpr uint32_t kHdmiPending = 1u << 29, kHdmiEnable = 1u << 28, kHdmiAck = 1u << 29;

constexpr AmdR600HpdPin kDce2Pins[3] = {{0x7D00, 0x7D04, 0x7D08}, {0x7D10, 0x7D14, 0x7D18}, {0x7D24, 0x7D28, 0x7D2C}};
constexpr AmdR600HpdPin kDce3Pins[6] = {{0x7D08, 0x7D00, 0x7D04}, {0x7D14, 0x7D0C, 0x7D10}, {0x7D20, 0x7D18, 0x7D1C},
                                        {0x7D2C, 0x7D24, 0x7D28}, {0x7DC8, 0x7DC0, 0x7DC4}, {0x7DFC, 0x7DF4, 0x7DF8}};
// 14.3 source 19: data value -> pin (0xFF: none).
constexpr uint8_t kHpdData[13] = {0, 1, 0xFF, 0xFF, 2, 3, 0xFF, 0xFF, 0xFF, 0xFF, 4, 0xFF, 5};

uint32_t high8(uint64_t address) { return static_cast<uint32_t>(address >> 32) & 0xFF; }
// The counters are written by the interrupt routine and read by anyone: relaxed atomics.
void bump(uint32_t& counter) { __atomic_fetch_add(&counter, 1, __ATOMIC_RELAXED); }

}  // namespace

// --- 12.1

uint32_t hpd_pin_count(const AmdR600Chip& chip) { return chip.display() == AmdR600Display::Dce2 ? 3 : 6; }

bool hpd_pin(const AmdR600Chip& chip, uint32_t pin, AmdR600HpdPin* out) {
  if (pin >= hpd_pin_count(chip)) [[unlikely]] return false;
  *out = chip.display() == AmdR600Display::Dce2 ? kDce2Pins[pin] : kDce3Pins[pin];
  return true;
}

uint32_t hpd_enable_value(const AmdR600Chip& chip) {
  switch (chip.display()) {
    case AmdR600Display::Dce2: return r6::kDcHotPlugDetect3Control_DcHotPlugDetectxEn.mask();
    case AmdR600Display::Dce3: return r6::kDcHpd6Control_DcHpdxConnectionTimer.place(0x9C4) | r6::kDcHpd6Control_DcHpdxRxIntTimer.place(0xFA);
    case AmdR600Display::Dce32:
      return r6::kDcHpd6Control_DcHpdxConnectionTimer.place(0x9C4) | r6::kDcHpd6Control_DcHpdxRxIntTimer.place(0xFA) |
             r6::kDcHpd6Control_DcHpdxEn.mask();
  }
  return 0;
}

bool hpd_enable(AmdR600Mmio& mmio, uint32_t pin, bool on) {
  AmdR600HpdPin regs;
  if (!hpd_pin(mmio.chip(), pin, &regs)) [[unlikely]] return false;
  mmio.write(regs.control, on ? hpd_enable_value(mmio.chip()) : 0);
  return hpd_set_polarity(mmio, pin);
}

bool hpd_sense(AmdR600Mmio& mmio, uint32_t pin) {
  AmdR600HpdPin regs;
  if (!hpd_pin(mmio.chip(), pin, &regs)) [[unlikely]] return false;
  return (mmio.read(regs.int_status) & kHpdSense) != 0;
}

bool hpd_set_polarity(AmdR600Mmio& mmio, uint32_t pin) {
  AmdR600HpdPin regs;
  if (!hpd_pin(mmio.chip(), pin, &regs)) [[unlikely]] return false;
  const bool connected = (mmio.read(regs.int_status) & kHpdSense) != 0;
  (void)mmio.update(regs.int_control, kHpdIntPolarity, connected ? 0 : kHpdIntPolarity);
  return true;
}

// --- 14.1

bool AmdR600Irq::init(ArrayView<uint32_t> ring, uint64_t gpu) {
  const uint64_t bytes = ring.size() * 4;
  if (bytes < ih::kMinRingBytes || bytes > ih::kMaxRingBytes || (bytes & (bytes - 1)) != 0 || (gpu & 0xFF) != 0 || (gpu >> 40) != 0) [[unlikely]] {
    return false;
  }
  ring_ = ring;
  gpu_ = gpu;
  mask_ = static_cast<uint32_t>(bytes - 1);
  rptr_ = 0;
  return true;
}

void AmdR600Irq::disable() {
  mmio_.clear_bits(r6::kIhCntl, r6::kIhCntl_EnableIntr.mask());
  mmio_.clear_bits(r6::kIhRbCntl, r6::kIhRbCntl_IhRbEnable.mask());
  mmio_.write(r6::kIhRbRptr, 0);
  mmio_.write(r6::kIhRbWptr, 0);
  enabled_ = false;
  rptr_ = 0;
  clear_all();
}

bool AmdR600Irq::enable(uint64_t dummy_page, bool msi) {
  if (ring_.empty()) [[unlikely]] return false;
  msi_ = msi;
  mmio_.write(r6::kInterruptCntl2, static_cast<uint32_t>(dummy_page >> 8));                              // step 3
  mmio_.clear_bits(r6::kInterruptCntl, r6::kInterruptCntl_IhDummyRdOverride.mask() | r6::kInterruptCntl_IhReqNonsnoopEn.mask());
  mmio_.write(r6::kIhRbBase, static_cast<uint32_t>(gpu_ >> 8));                                          // step 4
  uint32_t cntl = r6::kIhRbCntl_IhWptrOverflowEnable.mask() | r6::kIhRbCntl_IhWptrOverflowClear.mask() |  // step 5
                  (static_cast<uint32_t>(__builtin_ctz((mask_ + 1) / 4)) << 1);
  if (writeback_.enabled()) cntl |= r6::kIhRbCntl_IhWptrWritebackEnable.mask();
  mmio_.write(r6::kIhRbCntl, cntl);
  if (writeback_.enabled()) {
    const uint64_t address = writeback_.gpu + wb::kIhWptr;
    mmio_.write(r6::kIhRbWptrAddrLo, static_cast<uint32_t>(address) & 0xFFFFFFFCu);
    mmio_.write(r6::kIhRbWptrAddrHi, high8(address));
  }
  mmio_.write(r6::kIhRbRptr, 0);                                                                         // step 6
  mmio_.write(r6::kIhRbWptr, 0);
  rptr_ = 0;
  mmio_.write(r6::kIhCntl, r6::kIhCntl_McWrreqCredit.place(0x10) | r6::kIhCntl_McWrCleanCnt.place(0x10) |  // step 7
                               (msi ? r6::kIhCntl_RptrRearm.mask() : 0));
  clear_all();                                                                                          // step 8
  mmio_.set_bits(r6::kIhCntl, r6::kIhCntl_EnableIntr.mask());
  mmio_.set_bits(r6::kIhRbCntl, r6::kIhRbCntl_IhRbEnable.mask());
  enabled_ = true;
  return true;
}

void AmdR600Irq::suspend() { disable(); }

// --- 14.2

uint32_t AmdR600Irq::hdmi_base(uint32_t block) const {
  if (block == 0) return r6::kHdmi0Control;
  return mmio_.chip().display() == AmdR600Display::Dce2 ? r6::kHdmi1Control : r6::kDce3Hdmi1Control;
}

uint32_t AmdR600Irq::thermal_register() const {
  const AmdR600Chip& chip = mmio_.chip();
  if (chip.r7xx()) return r6::kRv770CgThermalInt;
  return chip.is(Family::R600) ? 0 : r6::kCgThermalInt;   // R600 itself has no thermal interrupt
}

void AmdR600Irq::set_enables(uint64_t enabled) {
  const AmdR600Chip& chip = mmio_.chip();
  auto on = [enabled](IrqSource source) { return (enabled & amd_radeon::irq_bit(source)) != 0; };
  uint32_t cp = r6::kCpIntCntl_CntxBusyIntEnable.mask() | r6::kCpIntCntl_CntxEmptyIntEnable.mask();
  if (on(amd_radeon::irq_ring(RingIndex::Gfx))) cp |= r6::kCpIntCntl_RbIntEnable.mask() | r6::kCpIntCntl_TimeStampIntEnable.mask();
  mmio_.write(r6::kCpIntCntl, cp);
  (void)mmio_.update(r6::kDmaCntl, r6::kDmaCntl_TrapEnable.mask(),
                     on(amd_radeon::irq_ring(RingIndex::Dma0)) ? r6::kDmaCntl_TrapEnable.mask() : 0);
  uint32_t mode = 0;
  for (uint32_t c = 0; c < kCrtcCount; ++c) mode |= on(amd_radeon::irq_vblank(c)) ? kVblankMask[c] : 0;
  mmio_.write(r6::kDxmodeIntMask, mode);
  for (uint32_t c = 0; c < kCrtcCount; ++c) mmio_.write(kGrphControl[c], kPflipMask);   // flips are always on
  for (uint32_t p = 0; p < hpd_pin_count(chip); ++p) {
    AmdR600HpdPin pin;
    if (hpd_pin(chip, p, &pin)) (void)mmio_.update(pin.int_control, kHpdIntEnable, on(amd_radeon::irq_hpd(p)) ? kHpdIntEnable : 0);
  }
  for (uint32_t b = 0; b < kHdmiBlocks; ++b) {
    (void)mmio_.update(hdmi_base(b) + kHdmiPacketControl, kHdmiEnable, on(amd_radeon::irq_afmt(b)) ? kHdmiEnable : 0);
  }
  if (const uint32_t thermal = thermal_register()) {
    const uint32_t masks = r6::kCgThermalInt_ThermIntMaskHigh.mask() | r6::kCgThermalInt_ThermIntMaskLow.mask();
    (void)mmio_.update(thermal, masks, on(IrqSource::Thermal) ? 0 : masks);   // a clear mask bit enables that direction
  }
  mmio_.write(r6::kGrbmIntCntl, on(IrqSource::GuiIdle) ? r6::kGrbmIntCntl_GuiIdleIntEnable.mask() : 0);
  mmio_.posting_read(r6::kSrbmStatus);
}

void AmdR600Irq::clear_all() {
  const AmdR600Chip& chip = mmio_.chip();
  mmio_.write(r6::kCpIntCntl, r6::kCpIntCntl_CntxBusyIntEnable.mask() | r6::kCpIntCntl_CntxEmptyIntEnable.mask());
  mmio_.clear_bits(r6::kDmaCntl, r6::kDmaCntl_TrapEnable.mask());
  mmio_.write(r6::kGrbmIntCntl, 0);
  mmio_.write(r6::kDxmodeIntMask, 0);
  for (uint32_t c = 0; c < kCrtcCount; ++c) mmio_.write(kGrphControl[c], 0);
  const bool dce2 = chip.display() == AmdR600Display::Dce2;
  mmio_.write(dce2 ? r6::kDacaAutodetectIntControl : r6::kDce3DacaAutodetectIntControl, 0);
  mmio_.write(dce2 ? r6::kDacbAutodetectIntControl : r6::kDce3DacbAutodetectIntControl, 0);
  for (uint32_t p = 0; p < hpd_pin_count(chip); ++p) {
    AmdR600HpdPin pin;
    if (hpd_pin(chip, p, &pin)) mmio_.write(pin.int_control, mmio_.read(pin.int_control) & kHpdIntPolarity);
  }
  for (uint32_t b = 0; b < kHdmiBlocks; ++b) mmio_.clear_bits(hdmi_base(b) + kHdmiPacketControl, kHdmiEnable);
  if (const uint32_t thermal = thermal_register()) {
    mmio_.set_bits(thermal, r6::kCgThermalInt_ThermIntMaskHigh.mask() | r6::kCgThermalInt_ThermIntMaskLow.mask());
  }
  ack_display();
  latched_ = Latched{};
}

void AmdR600Irq::ack_display() {
  const AmdR600Chip& chip = mmio_.chip();
  for (uint32_t c = 0; c < kCrtcCount; ++c) {
    if (mmio_.read(kGrphStatus[c]) & kOccurred) {
      mmio_.write(kGrphStatus[c], kPflipClear);
      latched_.pflip |= 1u << c;
    }
    if (mmio_.read(kVblankStatus[c]) & kOccurred) {
      mmio_.write(kVblankStatus[c], kModeAck);
      latched_.vblank |= 1u << c;
    }
    if (mmio_.read(kVlineStatus[c]) & kOccurred) {
      mmio_.write(kVlineStatus[c], kModeAck);
      latched_.vline |= 1u << c;
    }
  }
  for (uint32_t p = 0; p < hpd_pin_count(chip); ++p) {
    AmdR600HpdPin pin;
    if (hpd_pin(chip, p, &pin) && (mmio_.read(pin.int_status) & kHpdIntStatus)) {
      mmio_.set_bits(pin.int_control, kHpdIntAck);
      latched_.hpd |= 1u << p;
    }
  }
  for (uint32_t b = 0; b < kHdmiBlocks; ++b) {
    if (mmio_.read(hdmi_base(b) + kHdmiStatus) & kHdmiPending) {
      mmio_.set_bits(hdmi_base(b) + kHdmiPacketControl, kHdmiAck);
      latched_.hdmi |= 1u << b;
    }
  }
}

// --- 14.1 processing

uint32_t AmdR600Irq::read_wptr() {
  uint32_t wptr = 0;
  if (!msi_ || !writeback_.enabled()) wptr = mmio_.read(r6::kIhRbWptr);   // without MSI: also tells whether it is ours
  if (writeback_.enabled()) wptr = writeback_.read(wb::kIhWptr);
  return wptr;
}

bool AmdR600Irq::take(uint32_t& bits, uint32_t bit) {
  if ((bits & (1u << bit)) == 0) [[unlikely]] {
    bump(stats_.spurious);
    return false;
  }
  bits &= ~(1u << bit);
  return true;
}

void AmdR600Irq::dispatch(uint32_t source, uint32_t data, IAmdR600IrqSink& sink) {
  switch (source) {
    case ih::kSourceCrtc1:
    case ih::kSourceCrtc2: {
      const uint32_t crtc = source == ih::kSourceCrtc1 ? 0 : 1;
      if (data == 0) {
        if (take(latched_.vblank, crtc)) sink.vblank(crtc);
      } else if (data == 1) {
        if (take(latched_.vline, crtc)) sink.vline(crtc);
      } else {
        bump(stats_.unknown);
      }
      return;
    }
    case ih::kSourcePflip1:
    case ih::kSourcePflip2: {
      const uint32_t crtc = source == ih::kSourcePflip1 ? 0 : 1;
      if (take(latched_.pflip, crtc)) sink.page_flip(crtc);
      return;
    }
    case ih::kSourceHpd: {
      const uint32_t pin = data < sizeof(kHpdData) ? kHpdData[data] : 0xFF;
      if (pin == 0xFF || pin >= hpd_pin_count(mmio_.chip())) [[unlikely]] {
        bump(stats_.unknown);
        return;
      }
      if (take(latched_.hpd, pin)) {
        (void)hpd_set_polarity(mmio_, pin);
        sink.hotplug(pin);
      }
      return;
    }
    case ih::kSourceHdmi:
      if (data != 4 && data != 5) [[unlikely]] {
        bump(stats_.unknown);
        return;
      }
      if (take(latched_.hdmi, data - 4)) sink.audio_format(data - 4);
      return;
    case ih::kSourceUvd: sink.fence(RingIndex::Uvd); return;
    case ih::kSourceCpRing:
    case ih::kSourceCpIb1:
    case ih::kSourceCpIb2:
    case ih::kSourceCpEop: sink.fence(RingIndex::Gfx); return;
    case ih::kSourceDma: sink.fence(RingIndex::Dma0); return;
    case ih::kSourceThermalHigh: sink.thermal(true); return;
    case ih::kSourceThermalLow: sink.thermal(false); return;
    case ih::kSourceGuiIdle: sink.gui_idle(); return;
    default: bump(stats_.unknown); return;
  }
}

uint32_t AmdR600Irq::process(IAmdR600IrqSink& sink) {
  if (!enabled_ || ring_.empty()) return 0;
  if (__atomic_exchange_n(&busy_, true, __ATOMIC_ACQUIRE)) return 0;   // another CPU is walking the ring
  const uint32_t record_mask = mask_ & ~(ih::kRecordBytes - 1);
  uint32_t handled = 0;
  // At most two ring's worth per call, so a chip that keeps reporting overflow cannot hold the CPU in the routine; the rest waits
  // for the next interrupt.
  const uint32_t budget = 2 * ((mask_ + 1) / ih::kRecordBytes);
  uint32_t wptr = read_wptr();
  while (handled < budget) {
    if (wptr & r6::kIhRbWptr_RbOverflow.mask()) [[unlikely]] {
      bump(stats_.overflows);
      rptr_ = (wptr + ih::kRecordBytes) & record_mask;   // the oldest record not overwritten
      mmio_.set_bits(r6::kIhRbCntl, r6::kIhRbCntl_IhWptrOverflowClear.mask());
    }
    wptr &= record_mask;
    if (wptr == rptr_) break;
    ack_display();
    while (rptr_ != wptr && handled < budget) {
      const uint32_t index = rptr_ / 4;
      const uint32_t source = __atomic_load_n(&ring_[index], __ATOMIC_ACQUIRE) & 0xFF;
      const uint32_t data = __atomic_load_n(&ring_[index + 1], __ATOMIC_ACQUIRE) & 0x0FFFFFFF;
      dispatch(source, data, sink);
      bump(stats_.records);
      ++handled;
      rptr_ = (rptr_ + ih::kRecordBytes) & mask_;
      mmio_.write(r6::kIhRbRptr, rptr_);
    }
    wptr = read_wptr();   // step 5: more may have come meanwhile
  }
  __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
  return handled;
}

AmdR600IrqStats AmdR600Irq::stats() const {
  AmdR600IrqStats s;
  s.records = __atomic_load_n(&stats_.records, __ATOMIC_RELAXED);
  s.overflows = __atomic_load_n(&stats_.overflows, __ATOMIC_RELAXED);
  s.spurious = __atomic_load_n(&stats_.spurious, __ATOMIC_RELAXED);
  s.unknown = __atomic_load_n(&stats_.unknown, __ATOMIC_RELAXED);
  return s;
}

}  // namespace hardware::amd_r600
