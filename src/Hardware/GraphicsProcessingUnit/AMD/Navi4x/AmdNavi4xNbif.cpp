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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"

namespace hardware::amd_navi4x {
namespace {

// The common field layout of every S2A entry (section 4), taken from entry 0's generated fields.
constexpr driver::RegisterField kEnable = reg::kGdcS2a0S2aDoorbellEntry0Ctrl_S2aDoorbellPort0Enable;
constexpr driver::RegisterField kAwid = reg::kGdcS2a0S2aDoorbellEntry0Ctrl_S2aDoorbellPort0Awid;
constexpr driver::RegisterField kRangeOffset = reg::kGdcS2a0S2aDoorbellEntry0Ctrl_S2aDoorbellPort0RangeOffset;
constexpr driver::RegisterField kRangeSize = reg::kGdcS2a0S2aDoorbellEntry0Ctrl_S2aDoorbellPort0RangeSize;
constexpr driver::RegisterField kAwaddr = reg::kGdcS2a0S2aDoorbellEntry0Ctrl_S2aDoorbellPort0Awaddr3128Value;
constexpr uint32_t kChanged = kEnable.mask() | kAwid.mask() | kRangeOffset.mask() | kRangeSize.mask() | kAwaddr.mask();

constexpr bool fits(driver::RegisterField f, uint32_t value) { return value <= (f.mask() >> f.shift); }

S2aStatus program_entry(AmdNavi4xMmio& mmio, S2aEntry entry, uint32_t awid, uint32_t offset, uint32_t size, uint32_t awaddr) {
  if (!fits(kAwid, awid) || !fits(kRangeOffset, offset) || !fits(kRangeSize, size) || !fits(kAwaddr, awaddr)) [[unlikely]] {
    return S2aStatus::kBadValue;
  }
  const reg::Reg r = s2a_register(entry);
  mmio.write(r, s2a_value(mmio.read(r), awid, offset, size, awaddr));
  return S2aStatus::kOk;
}

}  // namespace

reg::Reg s2a_register(S2aEntry entry) {
  switch (entry) {
    case S2aEntry::kGfx: return reg::kGdcS2a0S2aDoorbellEntry0Ctrl;
    case S2aEntry::kIh: return reg::kGdcS2a0S2aDoorbellEntry1Ctrl;
    case S2aEntry::kSdma: return reg::kGdcS2a0S2aDoorbellEntry2Ctrl;
    case S2aEntry::kGfx2: return reg::kGdcS2a0S2aDoorbellEntry3Ctrl;
    case S2aEntry::kVcn0: return reg::kGdcS2a0S2aDoorbellEntry4Ctrl;
    case S2aEntry::kVcn1OrVpe: break;
  }
  return reg::kGdcS2a0S2aDoorbellEntry5Ctrl;
}

uint32_t s2a_value(uint32_t old, uint32_t awid, uint32_t range_offset, uint32_t range_size, uint32_t awaddr) {
  return (old & ~kChanged) | kEnable.place(1) | kAwid.place(awid) | kRangeOffset.place(range_offset) | kRangeSize.place(range_size) |
         kAwaddr.place(awaddr);
}

void s2a_program_gfx(AmdNavi4xMmio& mmio) {
  mmio.write(reg::kGdcS2a0S2aDoorbellEntry0Ctrl, kS2aEntryGfx);
  mmio.write(reg::kGdcS2a0S2aDoorbellEntry3Ctrl, kS2aEntryGfx2);
}

S2aStatus s2a_program_ih(AmdNavi4xMmio& mmio, uint32_t ih_doorbell_index) {
  return program_entry(mmio, S2aEntry::kIh, 0x0, doorbell::dword_index(ih_doorbell_index), kS2aIhRangeSize, 0x0);
}

S2aStatus s2a_program_sdma(AmdNavi4xMmio& mmio, uint32_t sdma0_doorbell_index, uint32_t engines) {
  if (engines == 0 || engines > 4) [[unlikely]] return S2aStatus::kBadValue;
  return program_entry(mmio, S2aEntry::kSdma, 0xE, doorbell::dword_index(sdma0_doorbell_index), doorbell::kSdmaSlotsPerEngine * engines, 0x3);
}

S2aStatus s2a_program_vcn0(AmdNavi4xMmio& mmio, uint32_t doorbell_index) {
  return program_entry(mmio, S2aEntry::kVcn0, 0x4, doorbell::dword_index(doorbell_index), kS2aVcnRangeSize, 0x4);
}

S2aStatus s2a_program_entry5(AmdNavi4xMmio& mmio, S2aSecondEngine engine, uint32_t doorbell_index) {
  const uint32_t id = engine == S2aSecondEngine::kVcn1 ? 0x7 : 0xF;
  return program_entry(mmio, S2aEntry::kVcn1OrVpe, id, doorbell::dword_index(doorbell_index), kS2aVcnRangeSize, id);
}

void s2a_disable(AmdNavi4xMmio& mmio, S2aEntry entry) {
  const reg::Reg r = s2a_register(entry);
  mmio.write(r, mmio.read(r) & ~kRangeSize.mask());
}

void clear_no_soft_reset_strap(AmdNavi4xMmio& mmio) {
  (void)mmio.write_field(reg::kRccDev0Epf2Strap2, reg::kRccDev0Epf2Strap2_StrapNoSoftResetDev0F2, 0);
}

HdpRemap hdp_remap(AmdNavi4xMmio& mmio, uint32_t cpu_page_bytes, bool virtual_function) {
  HdpRemap remap;
  if (cpu_page_bytes == 4096 && !virtual_function) {
    remap.hole = true;
    remap.mem_flush_byte = kHdpRemapHole;
    remap.reg_flush_byte = kHdpRemapHole + 4;
    return remap;
  }
  const uint32_t word = mmio.word(reg::kBifBxPf0HdpMemCoherencyFlushCntl);
  remap.mem_flush_byte = word == kNoWord ? 0 : word * 4;
  remap.reg_flush_byte = 0;   // no hole: only the memory flush register is named (section 4)
  return remap;
}

void program_hdp_remap(AmdNavi4xMmio& mmio, const HdpRemap& remap) {
  if (!remap.hole) return;
  mmio.write(reg::kBifBx0RemapHdpMemFlushCntl, remap.mem_flush_byte);
  mmio.write(reg::kBifBx0RemapHdpRegFlushCntl, remap.reg_flush_byte);
}

void hdp_flush(AmdNavi4xMmio& mmio, const HdpRemap& remap) {
  // AmdgpuCore.md 6.9: write 0 to the (remapped) memory flush register, then read RCC_CONFIG_MEMSIZE back so that the write has landed.
  // (Navi4x.md 6.5 says "write 1"; the two documents disagree, see the open gaps of the status file.)
  if (remap.mem_flush_byte == 0) [[unlikely]] return;
  mmio.write_word(remap.mem_flush_byte / 4, 0);
  (void)mmio.read(reg::kRccDev0Epf0RccConfigMemsize);
}

void set_selfring_aperture(AmdNavi4xMmio& mmio, bool enable, uint64_t doorbell_bus_address) {
  if (!enable) {
    mmio.write(reg::kBifBxPf0DoorbellSelfringGpaAperCntl, 0);
    return;
  }
  mmio.write(reg::kBifBxPf0DoorbellSelfringGpaAperBaseLow, static_cast<uint32_t>(doorbell_bus_address));
  mmio.write(reg::kBifBxPf0DoorbellSelfringGpaAperBaseHigh, static_cast<uint32_t>(doorbell_bus_address >> 32));
  mmio.write(reg::kBifBxPf0DoorbellSelfringGpaAperCntl, reg::kBifBxPf0DoorbellSelfringGpaAperCntl_DoorbellSelfringGpaAperEn.place(1) |
                                                            reg::kBifBxPf0DoorbellSelfringGpaAperCntl_DoorbellSelfringGpaAperMode.place(1));
}

void set_hdp_memory_power(AmdNavi4xMmio& mmio, bool gate) {
  const uint32_t override_bit = reg::kHdpClkCntl_RcMemClkSoftOverride.mask();
  (void)mmio.update(reg::kHdpClkCntl, override_bit, override_bit);
  const uint32_t all = reg::kHdpMemPowerCtrl_AtomicMemPowerCtrlEn.mask() | reg::kHdpMemPowerCtrl_AtomicMemPowerLsEn.mask() |
                       reg::kHdpMemPowerCtrl_AtomicMemPowerDsEn.mask() | reg::kHdpMemPowerCtrl_AtomicMemPowerSdEn.mask() |
                       reg::kHdpMemPowerCtrl_RcMemPowerCtrlEn.mask() | reg::kHdpMemPowerCtrl_RcMemPowerLsEn.mask() |
                       reg::kHdpMemPowerCtrl_RcMemPowerDsEn.mask() | reg::kHdpMemPowerCtrl_RcMemPowerSdEn.mask();
  (void)mmio.update(reg::kHdpMemPowerCtrl, all, 0);
  if (gate) {
    // Shut-down mode for both memories, then both control enables (step 3).
    const uint32_t sd = reg::kHdpMemPowerCtrl_AtomicMemPowerSdEn.mask() | reg::kHdpMemPowerCtrl_RcMemPowerSdEn.mask();
    (void)mmio.update(reg::kHdpMemPowerCtrl, sd, sd);
    const uint32_t ctrl = reg::kHdpMemPowerCtrl_AtomicMemPowerCtrlEn.mask() | reg::kHdpMemPowerCtrl_RcMemPowerCtrlEn.mask();
    (void)mmio.update(reg::kHdpMemPowerCtrl, ctrl, ctrl);
  }
  (void)mmio.update(reg::kHdpClkCntl, override_bit, 0);
}

bool program_aspm(AmdNavi4xMmio& mmio, bool ltr_supported) {
  if (!mmio.has(reg::kPcieLcCntl)) [[unlikely]] return false;
  using namespace reg;
  const uint32_t inactivity = kPcieLcCntl_LcL0sInactivity.mask() | kPcieLcCntl_LcL1Inactivity.mask();
  mmio.update_if_changed(kPcieLcCntl, inactivity | kPcieLcCntl_LcPmiToL1Dis.mask(), kPcieLcCntl_LcPmiToL1Dis.mask());        // 1
  mmio.update_if_changed(kPcieLcCntl7, kPcieLcCntl7_LcNbifAspmInputEn.mask(), kPcieLcCntl7_LcNbifAspmInputEn.mask());        // 2
  mmio.update_if_changed(kPcieLcCntl3, kPcieLcCntl3_LcDscDontEnterL23AfterPmeAck.mask(),
                         kPcieLcCntl3_LcDscDontEnterL23AfterPmeAck.mask());                                                  // 3
  const uint32_t strap3 = kRccStrap0RccBifStrap3_StrapVlinkAspmIdleTimer.mask() | kRccStrap0RccBifStrap3_StrapVlinkPmL1EntryTimer.mask();
  mmio.update_if_changed(kRccStrap0RccBifStrap3, strap3, 0);                                                                // 4
  mmio.update_if_changed(kRccStrap0RccBifStrap5, kRccStrap0RccBifStrap5_StrapVlinkLdnEntryTimer.mask(), 0);
  const uint32_t pdwn = kPcieLcCntl2_LcAllowPdwnInL1.mask() | kPcieLcCntl2_LcAllowPdwnInL23.mask();
  mmio.update_if_changed(kPcieLcCntl2, pdwn | kPcieLcCntl2_LcRcvL0ToRcvL0sDis.mask(), pdwn);                                  // 6
  mmio.update_if_changed(kPcieLcCntl4, kPcieLcCntl4_LcL1Powerdown.mask(), kPcieLcCntl4_LcL1Powerdown.mask());                // 7
  mmio.update_if_changed(kPcieLcRxrecoverRxstandbyCntl, kPcieLcRxrecoverRxstandbyCntl_LcRxL0sStandbyEn.mask(),
                         kPcieLcRxrecoverRxstandbyCntl_LcRxL0sStandbyEn.mask());                                             // 8
  if (ltr_supported) {                                                                                                       // 9
    mmio.update_if_changed(kRccEpDev00EpPcieTxLtrCntl, 0xFFFFFFFFu, kLtrControlValue);
    mmio.update_if_changed(kRccStrap0RccBifStrap2, kRccStrap0RccBifStrap2_StrapLtrInAspml1Dis.mask(), 0);
  }
  // 10: OR the timer values into the (cleared) fields.
  const uint32_t s3 = mmio.read(kRccStrap0RccBifStrap3);
  mmio.update_if_changed(kRccStrap0RccBifStrap3, strap3,
                         s3 | kRccStrap0RccBifStrap3_StrapVlinkAspmIdleTimer.place(0x5DE0) | kRccStrap0RccBifStrap3_StrapVlinkPmL1EntryTimer.place(0x0010));
  const uint32_t s5 = mmio.read(kRccStrap0RccBifStrap5);
  mmio.update_if_changed(kRccStrap0RccBifStrap5, kRccStrap0RccBifStrap5_StrapVlinkLdnEntryTimer.mask(),
                         s5 | kRccStrap0RccBifStrap5_StrapVlinkLdnEntryTimer.place(0x0010));
  // 11: L0s inactivity |= 0, L1 inactivity |= 9, clear LC_PMI_TO_L1_DIS.
  const uint32_t lc = mmio.read(kPcieLcCntl);
  mmio.update_if_changed(kPcieLcCntl, inactivity | kPcieLcCntl_LcPmiToL1Dis.mask(),
                         (lc & inactivity) | kPcieLcCntl_LcL0sInactivity.place(0) | kPcieLcCntl_LcL1Inactivity.place(9));
  mmio.update_if_changed(kPcieLcCntl3, kPcieLcCntl3_LcDscDontEnterL23AfterPmeAck.mask(), 0);                                // 12
  return true;
}

bool program_interrupt_control(AmdNavi4xMmio& mmio, uint64_t dummy_page_bus_address) {
  if ((dummy_page_bus_address & 0xFFu) != 0 || (dummy_page_bus_address >> 40) != 0) [[unlikely]] return false;
  mmio.write(reg::kBifBx0InterruptCntl2, static_cast<uint32_t>(dummy_page_bus_address >> 8));
  const uint32_t bits = reg::kBifBx0InterruptCntl_IhDummyRdOverride.mask() | reg::kBifBx0InterruptCntl_IhReqNonsnoopEn.mask();
  (void)mmio.update(reg::kBifBx0InterruptCntl, bits, 0);
  return true;
}

bool set_doorbell_aperture(AmdNavi4xMmio& mmio, bool enable) {
  if (!mmio.has(kDoorbellAperEn)) [[unlikely]] return false;
  (void)mmio.write_field(kDoorbellAperEn, kDoorbellAperEn_BifDoorbellAperEn, enable ? 1u : 0u);
  return true;
}

uint32_t vram_mib(AmdNavi4xMmio& mmio) { return mmio.read(reg::kRccDev0Epf0RccConfigMemsize); }

uint32_t virtualization_caps(AmdNavi4xMmio& mmio, bool hypervisor_present) {
  return amd_core::detect_virtualization(mmio.read(kRccIovFuncIdentifier), hypervisor_present);
}

bool sos_alive(AmdNavi4xMmio& mmio) { return mmio.read(reg::kMpaspSmnC2pmsg81) != 0; }

bool sos_changed_across_resume(AmdNavi4xMmio& mmio) {
  const uint32_t first = mmio.read(reg::kMpaspSmnC2pmsg81);
  mmio.delay_us(100'000);
  return mmio.read(reg::kMpaspSmnC2pmsg81) != first;
}

}  // namespace hardware::amd_navi4x
