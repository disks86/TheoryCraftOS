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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace egd = reg::egd;
namespace ni = reg::ni;
using amd_radeon::IrqSource;
using amd_radeon::RingIndex;

constexpr uint32_t kCrtcOffset[6] = {egd::kEvergreenCrtc0RegisterOffset, egd::kEvergreenCrtc1RegisterOffset,
                                     egd::kEvergreenCrtc2RegisterOffset, egd::kEvergreenCrtc3RegisterOffset,
                                     egd::kEvergreenCrtc4RegisterOffset, egd::kEvergreenCrtc5RegisterOffset};
constexpr uint32_t kHpdIntControl[6] = {eg::kDcHpd1IntControl, eg::kDcHpd2IntControl, eg::kDcHpd3IntControl,
                                        eg::kDcHpd4IntControl, eg::kDcHpd5IntControl, eg::kDcHpd6IntControl};
constexpr uint32_t kDispStatus[6] = {eg::kDispInterruptStatus, eg::kDispInterruptStatusContinue, eg::kDispInterruptStatusContinue2,
                                     eg::kDispInterruptStatusContinue3, eg::kDispInterruptStatusContinue4,
                                     eg::kDispInterruptStatusContinue5};
constexpr uint32_t kHpdPins = 6;

// 14.2: the bits of a pipe's DISP_INTERRUPT_STATUS register (the same in all six).
constexpr uint32_t kDispVline = 1u << 2, kDispVblank = 1u << 3, kDispHpd = 1u << 17, kDispHpdRx = 1u << 18;
static_assert(eg::kDispInterruptStatus_LbD1VblankInterrupt.mask() == kDispVblank &&
              eg::kDispInterruptStatusContinue5_DcHpd6RxInterrupt.mask() == kDispHpdRx);

constexpr uint32_t kHpdIntEn = eg::kDcHpd6IntControl_DcHpdxIntEn.mask(), kHpdRxIntEn = eg::kDcHpd6IntControl_DcHpdxRxIntEn.mask(),
                   kHpdIntAck = eg::kDcHpd6IntControl_DcHpdxIntAck.mask(), kHpdRxIntAck = eg::kDcHpd6IntControl_DcHpdxRxIntAck.mask(),
                   kHpdPolarity = eg::kDcHpd6IntControl_DcHpdxIntPolarity.mask();
constexpr uint32_t kAfmtTrigger = eg::kAfmtAudioPacketControl_AfmtAzFormatWtrig.mask(),
                   kAfmtTriggerAck = eg::kAfmtAudioPacketControl_AfmtAzFormatWtrigAck.mask(),
                   kAfmtStatusTrigger = eg::kAfmtStatus_AfmtAzFormatWtrig.mask();
constexpr uint32_t kCpBusyEmpty = eg::kCpIntCntl_CntxBusyIntEnable.mask() | eg::kCpIntCntl_CntxEmptyIntEnable.mask();
constexpr uint32_t kThermalMasks = eg::kCgThermalInt_ThermIntMaskHigh.mask() | eg::kCgThermalInt_ThermIntMaskLow.mask();
static_assert(eg::kTnCgThermalIntCtrl_TnThermIntMaskHigh.mask() == eg::kCgThermalInt_ThermIntMaskHigh.mask() &&
              eg::kTnCgThermalIntCtrl_TnThermIntMaskLow.mask() == eg::kCgThermalInt_ThermIntMaskLow.mask());

uint32_t log2_of(uint32_t power_of_two) { return 31u - static_cast<uint32_t>(__builtin_clz(power_of_two)); }
uint32_t bit(RingIndex ring) { return 1u << static_cast<uint32_t>(ring); }

// Changes `mask` of a register to `wanted` only when it differs (14.1).
void update_if_needed(driver::IRegisterSpace& mmio, uint32_t reg, uint32_t mask, bool wanted) {
  const uint32_t old = mmio.read32(reg);
  const uint32_t value = wanted ? (old | mask) : (old & ~mask);
  if (value != old) mmio.write32(reg, value);
}

// The CP_INT_CNTL of Cayman ring `ring`, selected through SRBM_GFX_CNTL.RINGID.
void write_cayman_cp_int(driver::IRegisterSpace& mmio, uint32_t ring, uint32_t value) {
  mmio.write32(ni::kSrbmGfxCntl, ni::kSrbmGfxCntl_Ringid.place(ring));
  mmio.write32(ni::kCpIntCntl, value);
}

}  // namespace

void ih_disable(AmdEvergreenHardware& hw) {
  (void)hw.mmio.update32(eg::kIhCntl, eg::kIhCntl_EnableIntr.mask(), 0);
  (void)hw.mmio.update32(eg::kIhRbCntl, eg::kIhRbCntl_IhRbEnable.mask(), 0);
  hw.mmio.write32(eg::kIhRbRptr, 0);
  hw.mmio.write32(eg::kIhRbWptr, 0);
}

bool ih_program(AmdEvergreenHardware& hw, const IhSetup& setup) {
  const uint32_t bytes = setup.ring_bytes;
  if (bytes < 4096 || bytes > (eg::kIhRbWptr_WptrOffsetMask + 4) || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  if (((setup.ring_address | setup.writeback_address | setup.dummy_page_address) & 0xFF) != 0) [[unlikely]] return false;
  driver::IRegisterSpace& mmio = hw.mmio;
  // Step 3.
  mmio.write32(defs::kInterruptCntl2, static_cast<uint32_t>(setup.dummy_page_address >> 8));
  (void)mmio.update32(defs::kInterruptCntl, defs::kInterruptCntlIhDummyRdOverride | defs::kInterruptCntlIhReqNonsnoopEn, 0);
  // Step 4.
  mmio.write32(eg::kIhRbBase, static_cast<uint32_t>(setup.ring_address >> 8));
  // Step 5.
  uint32_t cntl = eg::kIhRbCntl_IhWptrOverflowEnable.mask() | eg::kIhRbCntl_IhWptrOverflowClear.mask() |
                  (log2_of(bytes / 4) << eg::kIhRbCntl_IhIbSizeShift);
  if (setup.writeback) cntl |= eg::kIhRbCntl_IhWptrWritebackEnable.mask();
  mmio.write32(eg::kIhRbCntl, cntl);
  const uint64_t wptr_wb = setup.writeback_address + wb::kIhWptr;
  mmio.write32(eg::kIhRbWptrAddrLo, static_cast<uint32_t>(wptr_wb) & 0xFFFFFFFCu);
  mmio.write32(eg::kIhRbWptrAddrHi, static_cast<uint32_t>(wptr_wb >> 32) & 0xFF);
  // Step 6.
  mmio.write32(eg::kIhRbRptr, 0);
  mmio.write32(eg::kIhRbWptr, 0);
  // Step 7.
  uint32_t ih_cntl = (0x10u << eg::kIhCntl_McWrreqCreditShift) | (0x10u << eg::kIhCntl_McWrCleanCntShift);
  if (setup.msi) ih_cntl |= eg::kIhCntl_RptrRearm.mask();
  mmio.write32(eg::kIhCntl, ih_cntl);
  return true;
}

void ih_enable(AmdEvergreenHardware& hw) {
  (void)hw.mmio.update32(eg::kIhCntl, eg::kIhCntl_EnableIntr.mask(), eg::kIhCntl_EnableIntr.mask());
  (void)hw.mmio.update32(eg::kIhRbCntl, eg::kIhRbCntl_IhRbEnable.mask(), eg::kIhRbCntl_IhRbEnable.mask());
}

bool ih_enabled(AmdEvergreenHardware& hw) {
  return (hw.mmio.read32(eg::kIhCntl) & eg::kIhCntl_EnableIntr.mask()) != 0 &&
         (hw.mmio.read32(eg::kIhRbCntl) & eg::kIhRbCntl_IhRbEnable.mask()) != 0;
}

DisplayInterrupts acknowledge_display(AmdEvergreenHardware& hw) {
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint32_t crtcs = hw.chip.crtc_count() < 6 ? hw.chip.crtc_count() : 6;
  const uint32_t afmts = hw.chip.afmt_block_count() < 6 ? hw.chip.afmt_block_count() : 6;
  uint32_t disp[6] = {}, grph[6] = {}, afmt[6] = {};
  for (uint32_t i = 0; i < crtcs; ++i) disp[i] = mmio.read32(kDispStatus[i]);
  for (uint32_t i = 0; i < afmts; ++i) afmt[i] = mmio.read32(eg::kAfmtStatus + kCrtcOffset[i]);
  for (uint32_t i = 0; i < crtcs; ++i) grph[i] = mmio.read32(eg::kGrphIntStatus + kCrtcOffset[i]);

  DisplayInterrupts seen;
  for (uint32_t i = 0; i < crtcs; ++i) {
    if (grph[i] & eg::kGrphIntStatus_GrphPflipIntOccurred.mask()) {
      mmio.write32(eg::kGrphIntStatus + kCrtcOffset[i], eg::kGrphIntStatus_GrphPflipIntClear.mask());
      seen.pflip |= 1u << i;
    }
    if (disp[i] & kDispVblank) {
      mmio.write32(eg::kVblankStatus + kCrtcOffset[i], eg::kVblankStatus_VblankAck.mask());
      seen.vblank |= 1u << i;
    }
    if (disp[i] & kDispVline) {
      mmio.write32(eg::kVlineStatus + kCrtcOffset[i], eg::kVlineStatus_VlineAck.mask());
      seen.vline |= 1u << i;
    }
  }
  // The HPD bits of pin n are in pipe n's register (only the registers of the chip's pipes are read).
  for (uint32_t pin = 0; pin < crtcs; ++pin) {
    if (disp[pin] & kDispHpd) {
      (void)mmio.update32(kHpdIntControl[pin], kHpdIntAck, kHpdIntAck);
      seen.hpd |= 1u << pin;
    }
    if (disp[pin] & kDispHpdRx) {
      (void)mmio.update32(kHpdIntControl[pin], kHpdRxIntAck, kHpdRxIntAck);
      seen.hpd_rx |= 1u << pin;
    }
  }
  for (uint32_t i = 0; i < afmts; ++i) {
    if (afmt[i] & kAfmtStatusTrigger) {
      (void)mmio.update32(eg::kAfmtAudioPacketControl + kCrtcOffset[i], kAfmtTriggerAck, kAfmtTriggerAck);
      seen.afmt |= 1u << i;
    }
  }
  return seen;
}

const char* vm_fault_client_name(uint32_t client_id) {
  // The eight backends' blocks of eleven clients at 16, 32, 80, 96, 144, 160, 208 and 224.
  constexpr uint32_t kBackendBase[8] = {16, 32, 80, 96, 144, 160, 208, 224};
  constexpr const char* kBackendClient[11] = {"CB", "CB_FMASK", "CB_CMASK", "CB_IMMED", "DB", "DB_HTILE", "SX", "DB_STEN",
                                              "TC_TFETCH", "TC_VFETCH", "VC"};
  for (const uint32_t base : kBackendBase) {
    if (client_id - base < 11) return kBackendClient[client_id - base];
  }
  switch (client_id) {
    case 51: return "RLC";
    case 55: return "DMA";
    case 56: return "HDP";
    case 112: return "CP";
    case 113:
    case 114: return "SH";
    case 115: return "VGT";
    case 178: return "IH";
    default: return "unknown";
  }
}

void AmdEvergreenIrqHardware::set_enables(uint64_t enabled) {
  if (!ih_enabled(hw_)) {   // 14.1: with the IH off everything is disabled instead
    clear_all();
    return;
  }
  driver::IRegisterSpace& mmio = hw_.mmio;
  const auto on = [enabled](IrqSource source) { return (enabled & amd_radeon::irq_bit(source)) != 0; };
  const bool cayman = hw_.chip.cayman_path();
  const uint32_t time_stamp = eg::kCpIntCntl_TimeStampIntEnable.mask();
  if (!cayman) {
    const uint32_t fence = on(amd_radeon::irq_ring(RingIndex::Gfx)) ? (eg::kCpIntCntl_RbIntEnable.mask() | time_stamp) : 0;
    mmio.write32(eg::kCpIntCntl, kCpBusyEmpty | fence);
  } else {
    constexpr RingIndex kRings[3] = {RingIndex::Gfx, RingIndex::Cp1, RingIndex::Cp2};
    for (uint32_t ring = 0; ring < 3; ++ring) {
      write_cayman_cp_int(mmio, ring, (ring == 0 ? kCpBusyEmpty : 0) | (on(amd_radeon::irq_ring(kRings[ring])) ? time_stamp : 0));
    }
  }
  (void)mmio.update32(eg::kDmaCntl, eg::kDmaCntl_TrapEnable.mask(), on(amd_radeon::irq_ring(RingIndex::Dma0)) ? eg::kDmaCntl_TrapEnable.mask() : 0);
  if (hw_.chip.has_second_dma()) {
    (void)mmio.update32(eg::kCaymanDma1Cntl, eg::kDmaCntl_TrapEnable.mask(),
                        on(amd_radeon::irq_ring(RingIndex::Dma1)) ? eg::kDmaCntl_TrapEnable.mask() : 0);
  }
  mmio.write32(eg::kGrbmIntCntl, 0);   // source 233 is never enabled

  const uint32_t crtcs = hw_.chip.crtc_count() < 6 ? hw_.chip.crtc_count() : 6;
  for (uint32_t i = 0; i < crtcs; ++i) {
    const bool vblank = on(amd_radeon::irq_vblank(i)) || on(amd_radeon::irq_pflip(i));
    update_if_needed(mmio, eg::kIntMask + kCrtcOffset[i], eg::kIntMask_VblankInt.mask(), vblank);
    update_if_needed(mmio, eg::kGrphIntControl + kCrtcOffset[i], eg::kGrphIntControl_GrphPflipInt.mask(), true);
  }
  for (uint32_t pin = 0; pin < kHpdPins; ++pin) {
    const bool hpd_on = on(amd_radeon::irq_hpd(pin)) || on(amd_radeon::irq_dp_short_pulse(pin));
    update_if_needed(mmio, kHpdIntControl[pin], kHpdIntEn | kHpdRxIntEn, hpd_on);
  }
  const uint32_t afmts = hw_.chip.afmt_block_count() < 6 ? hw_.chip.afmt_block_count() : 6;
  for (uint32_t i = 0; i < afmts; ++i) {
    update_if_needed(mmio, eg::kAfmtAudioPacketControl + kCrtcOffset[i], kAfmtTrigger, on(amd_radeon::irq_afmt(i)));
  }
  const bool thermal = on(IrqSource::Thermal);
  if (hw_.chip.is(Family::Aruba)) {
    const uint32_t old = hw_.windows.indexed_read(amd_radeon::IndexSpace::Smc, eg::kTnCgThermalIntCtrl);
    const uint32_t value = thermal ? (old | kThermalMasks) : (old & ~kThermalMasks);
    if (value != old) hw_.windows.indexed_write(amd_radeon::IndexSpace::Smc, eg::kTnCgThermalIntCtrl, value);
  } else {
    update_if_needed(mmio, eg::kCgThermalInt, kThermalMasks, thermal);
  }
  (void)mmio.read32(eg::kSrbmStatus);   // posting read (6.2)
}

void AmdEvergreenIrqHardware::clear_all() {
  driver::IRegisterSpace& mmio = hw_.mmio;
  if (!hw_.chip.cayman_path()) {
    mmio.write32(eg::kCpIntCntl, kCpBusyEmpty);
  } else {
    write_cayman_cp_int(mmio, 0, kCpBusyEmpty);
    write_cayman_cp_int(mmio, 1, 0);
    write_cayman_cp_int(mmio, 2, 0);
  }
  (void)mmio.update32(eg::kDmaCntl, eg::kDmaCntl_TrapEnable.mask(), 0);
  if (hw_.chip.has_second_dma()) (void)mmio.update32(eg::kCaymanDma1Cntl, eg::kDmaCntl_TrapEnable.mask(), 0);
  mmio.write32(eg::kGrbmIntCntl, 0);
  mmio.write32(eg::kSrbmIntCntl, 0);
  const uint32_t crtcs = hw_.chip.crtc_count() < 6 ? hw_.chip.crtc_count() : 6;
  for (uint32_t i = 0; i < crtcs; ++i) {
    mmio.write32(eg::kIntMask + kCrtcOffset[i], 0);
    mmio.write32(eg::kGrphIntControl + kCrtcOffset[i], 0);
  }
  if (!hw_.chip.dce5()) mmio.write32(eg::kDacaAutodetectIntControl, 0);   // DCE5 has one DAC
  mmio.write32(eg::kDacbAutodetectIntControl, 0);
  for (const uint32_t reg : kHpdIntControl) mmio.write32(reg, mmio.read32(reg) & kHpdPolarity);
  // And acknowledge whatever is still latched.
  (void)acknowledge_display(hw_);
}

bool AmdEvergreenIh::take_vm_fault(VmFault* fault) {
  if (!__atomic_exchange_n(&fault_pending_, false, __ATOMIC_ACQ_REL)) return false;
  fault->page = __atomic_load_n(&fault_page_, __ATOMIC_ACQUIRE);
  fault->status = __atomic_load_n(&fault_status_, __ATOMIC_ACQUIRE);
  return true;
}

uint32_t AmdEvergreenIh::read_wptr(bool* overflow) {
  const uint32_t raw = !writeback_.empty() ? wb::load(writeback_, wb::kIhWptr) : hw_.mmio.read32(eg::kIhRbWptr);
  *overflow = (raw & eg::kIhRbWptr_RbOverflow.mask()) != 0;
  const uint32_t mask = static_cast<uint32_t>(ring_.size() * 4) - 1;
  return raw & eg::kIhRbWptr_WptrOffsetMask & mask & ~(ih::kEntryBytes - 1);
}

void AmdEvergreenIh::decode(uint32_t source, uint32_t data) {
  const bool cayman = hw_.chip.cayman_path();
  if (source >= ih::kSrcCrtcFirst && source <= ih::kSrcCrtcLast) {
    const uint32_t crtc = source - ih::kSrcCrtcFirst;
    if (data == 0) mark(&vblank_, 1u << crtc);
    else if (data == 1) mark(&vline_, 1u << crtc);
    else __atomic_add_fetch(&unknown_, 1, __ATOMIC_RELAXED);
    wake_ = true;
    return;
  }
  if (source >= ih::kSrcPflipFirst && source <= ih::kSrcPflipLast && (source & 1) == 0) {
    mark(&pflip_, 1u << ((source - ih::kSrcPflipFirst) / 2));
    wake_ = true;
    return;
  }
  switch (source) {
    case ih::kSrcHpd:
      if (data < 6) common_.note_hotplug(data);
      else if (data < 12) common_.note_dp_short_pulse(data - 6);
      else __atomic_add_fetch(&unknown_, 1, __ATOMIC_RELAXED);
      return;
    case ih::kSrcAfmt:
      if (data < 6) common_.note_audio_format(data);
      else __atomic_add_fetch(&unknown_, 1, __ATOMIC_RELAXED);
      return;
    case ih::kSrcSrbmReadError:
      __atomic_store_n(&srbm_error_value_, hw_.mmio.read32(eg::kSrbmReadError), __ATOMIC_RELAXED);
      hw_.mmio.write32(eg::kSrbmIntAck, 1);
      __atomic_add_fetch(&srbm_errors_, 1, __ATOMIC_RELAXED);
      return;
    case ih::kSrcUvd:
      mark(&rings_, bit(RingIndex::Uvd));
      wake_ = true;
      return;
    case ih::kSrcVmFault0:
    case ih::kSrcVmFault1:
      __atomic_store_n(&fault_page_, hw_.mmio.read32(ni::kVmContext1ProtectionFaultAddr), __ATOMIC_RELEASE);
      __atomic_store_n(&fault_status_, hw_.mmio.read32(ni::kVmContext1ProtectionFaultStatus), __ATOMIC_RELEASE);
      (void)hw_.mmio.update32(ni::kVmContext1Cntl2, 1u, 1u);   // 9.4: clear the fault
      __atomic_store_n(&fault_pending_, true, __ATOMIC_RELEASE);
      __atomic_add_fetch(&vm_faults_, 1, __ATOMIC_RELAXED);
      wake_ = true;
      return;
    case ih::kSrcCpRb:
    case ih::kSrcCpIb1:
    case ih::kSrcCpIb2:
      mark(&rings_, bit(RingIndex::Gfx));
      wake_ = true;
      return;
    case ih::kSrcCpEop:
      if (!cayman || data == 0) mark(&rings_, bit(RingIndex::Gfx));
      else if (data == 1) mark(&rings_, bit(RingIndex::Cp1));
      else if (data == 2) mark(&rings_, bit(RingIndex::Cp2));
      else __atomic_add_fetch(&unknown_, 1, __ATOMIC_RELAXED);
      wake_ = true;
      return;
    case ih::kSrcDma0Trap:
      mark(&rings_, bit(RingIndex::Dma0));
      wake_ = true;
      return;
    case ih::kSrcDma1Trap:
      if (hw_.chip.has_second_dma()) {
        mark(&rings_, bit(RingIndex::Dma1));
        wake_ = true;
      } else {
        __atomic_add_fetch(&unknown_, 1, __ATOMIC_RELAXED);
      }
      return;
    case ih::kSrcThermalLowToHigh:
    case ih::kSrcThermalHighToLow:
      common_.note_thermal();
      return;
    case ih::kSrcGuiIdle:
      __atomic_store_n(&gui_idle_, true, __ATOMIC_RELEASE);
      wake_ = true;
      return;
    default:
      __atomic_add_fetch(&unknown_, 1, __ATOMIC_RELAXED);
      return;
  }
}

bool AmdEvergreenIh::on_interrupt() {
  if (ring_.size() < ih::kEntryBytes / 4) [[unlikely]] return false;
  const uint32_t mask = static_cast<uint32_t>(ring_.size() * 4) - 1;
  bool claimed = false;
  // The write pointer at which this call handled an overflow: the flag may still read as set until the IH has taken the clear, and
  // must not throw away the same ring twice.
  uint32_t overflow_at = ~0u;
  for (;;) {
    bool overflow = false;
    uint32_t wptr = read_wptr(&overflow);
    if (overflow && wptr == overflow_at) overflow = false;
    uint32_t rptr = __atomic_load_n(&rptr_, __ATOMIC_ACQUIRE);
    if (wptr == rptr && !overflow) return claimed;
    // Another core walks the ring: it looks at the write pointer again after it lets go (below), so nothing is lost.
    if (__atomic_exchange_n(&busy_, true, __ATOMIC_ACQ_REL)) return true;
    claimed = true;
    // Both pointers again now that this core owns the ring: the core that held it may have walked past the read pointer loaded above
    // and let go between that load and the exchange; walking from the old value would decode its records a second time.
    rptr = __atomic_load_n(&rptr_, __ATOMIC_ACQUIRE);
    wptr = read_wptr(&overflow);
    if (overflow && wptr == overflow_at) overflow = false;
    if (wptr == rptr && !overflow) {
      __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
      continue;   // looks once more: records that arrive after this read are seen by the next pass or by the next interrupt
    }
    wake_ = false;
    bool acknowledged = false;
    for (;;) {
      if (overflow) {
        // Records were lost: continue after the oldest one that is still valid and clear the flag.
        __atomic_add_fetch(&overflows_, 1, __ATOMIC_RELAXED);
        overflow_at = wptr;
        rptr = (wptr + ih::kEntryBytes) & mask;
        (void)hw_.mmio.update32(reg::eg::kIhRbCntl, reg::eg::kIhRbCntl_IhWptrOverflowClear.mask(),
                                reg::eg::kIhRbCntl_IhWptrOverflowClear.mask());
      }
      if (!acknowledged) {
        (void)acknowledge_display(hw_);
        acknowledged = true;
      }
      while (rptr != wptr) {
        const uint32_t source = wb::load(ring_, rptr) & 0xFF;
        const uint32_t data = wb::load(ring_, rptr + 4) & 0x0FFFFFFF;
        decode(source, data);
        rptr = (rptr + ih::kEntryBytes) & mask;
      }
      hw_.mmio.write32(reg::eg::kIhRbRptr, rptr);
      __atomic_store_n(&rptr_, rptr, __ATOMIC_RELEASE);
      wptr = read_wptr(&overflow);
      if (overflow && wptr == overflow_at) overflow = false;
      if (wptr == rptr && !overflow) break;
    }
    const bool wake = wake_;
    __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
    if (wake && work_ != nullptr) work_->signal();
    // Loop: a core that came in while this one held the ring returned at once, and its records may have arrived after the last read.
  }
}

}  // namespace hardware::amd_evergreen
