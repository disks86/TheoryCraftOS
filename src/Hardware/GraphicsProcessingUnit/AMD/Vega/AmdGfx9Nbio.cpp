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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"

namespace hardware::amd_gfx9 {

using namespace nbio_reg;

namespace {
constexpr uint32_t kDeadValue = 0xFFFFFFFFu;   // what every register of a device that lost power reads
}  // namespace

NbioFamily nbio_family(Chip chip) {
  const uint32_t nbio = chip_info(chip).ip.nbio;
  if (nbio >> 24 == 6) return NbioFamily::kNbio61;           // 6.1.0 Vega 10, 6.2.0 Vega 12
  if (nbio >> 16 == 0x0704) return NbioFamily::kNbio74;      // 7.4.0, 7.4.1, 7.4.4
  return NbioFamily::kNbio70;                                // 7.0.0, 7.0.1, 2.5.0 (the NBIO 7.0 code)
}

bool hdp_flush_needed(Chip chip, bool x86_64, bool passed_through, bool cpu_attached_xgmi) {
  if (cpu_attached_xgmi) return false;
  if (x86_64 && chip_info(chip).apu && !passed_through) return false;
  return true;
}

Optional<uint32_t> hdp_flush_bit(HdpFlushClient client, uint32_t pipe_or_engine) {
  switch (client) {
    case HdpFlushClient::kGraphics:
      if (pipe_or_engine >= 2) [[unlikely]] return {};
      return 1u << (kHdpFlushCp0 + pipe_or_engine);
    case HdpFlushClient::kCompute:
      if (pipe_or_engine >= 4) [[unlikely]] return {};
      return 1u << (kHdpFlushCp2 + pipe_or_engine);
    case HdpFlushClient::kKiq: return 1u << kHdpFlushCp9;
    case HdpFlushClient::kSdma:
      if (pipe_or_engine >= 2) [[unlikely]] return {};
      return 1u << (kHdpFlushSdma0 + pipe_or_engine);
  }
  return {};
}

bool AmdGfx9Nbio::smn_update_if_changed(uint32_t address, uint32_t mask, uint32_t value) {
  uint32_t old = 0;
  if (!mmio_.pcie_read(address, &old)) [[unlikely]] return false;
  const uint32_t updated = (old & ~mask) | (value & mask);
  if (updated == old) return true;
  return mmio_.pcie_write(address, updated);
}

NbioStatus AmdGfx9Nbio::init_registers() {
  // SMN goes through PCIE_INDEX2 / PCIE_DATA2 of NBIO segment 0 (7.1 step 1); these NBIO versions have no index-high register.
  mmio_.set_pcie_pair(nbio0_ + kPcieIndex2, nbio0_ + kPcieData2, 0);
  switch (family_) {
    case NbioFamily::kNbio61: {
      kernel::ScopedMutex guard(mutex_);
      const uint32_t config = kPcieConfigCntlCiSwusMaxReadRequestSizeMode | kPcieConfigCntlCiSwusMaxReadRequestSizePriv;
      if (!smn_update_if_changed(kSmnPcieConfigCntl, config, config)) [[unlikely]] return NbioStatus::kSmnFailed;
      if (!smn_update_if_changed(kSmnPcieCiCntl, kPcieCiCntlCiSlvOrderingDis, kPcieCiCntlCiSlvOrderingDis)) [[unlikely]] {
        return NbioStatus::kSmnFailed;
      }
      return NbioStatus::kOk;
    }
    case NbioFamily::kNbio70: return NbioStatus::kOk;   // nothing for these chips (7.1 step 1)
    case NbioFamily::kNbio74: {
      if (chip_ != Chip::kAldebaran || virtual_function_) return NbioStatus::kOk;   // 7.4.0 / 7.4.1: no init writes
      kernel::ScopedMutex guard(mutex_);
      const uint32_t w = word(kBacoCntl);
      const uint32_t baco = mmio_.read(w);
      if (baco & (kBacoEn | kBacoDummyEn)) mmio_.write(w, baco & ~(kBacoEn | kBacoDummyEn));
      return NbioStatus::kOk;
    }
  }
  return NbioStatus::kOk;
}

void AmdGfx9Nbio::remap_hdp(uint32_t cpu_page_bytes) {
  hdp_remapped_ = false;
  if (virtual_function_ || cpu_page_bytes != kHdpRemapPageBytes) return;
  mmio_.write(word(kRemapHdpMemFlushCntl), kHdpRemapByte & kRemapAddressMask);
  mmio_.write(word(kRemapHdpRegFlushCntl), (kHdpRemapByte + 4) & kRemapAddressMask);
  hdp_remapped_ = true;
}

void AmdGfx9Nbio::enable_doorbell_aperture(bool enable) {
  kernel::ScopedMutex guard(mutex_);
  (void)mmio_.update(word(kDoorbellAperEn), kDoorbellAperEnBit, enable ? kDoorbellAperEnBit : 0);
}

Optional<uint32_t> AmdGfx9Nbio::sdma_doorbell_range_index(uint32_t engine) const {
  if (engine >= chip_info(chip_).ip.sdma_count) [[unlikely]] return {};
  if (engine == 0) return kSdma0DoorbellRange;
  if (engine == 1) return kSdma1DoorbellRange;
  // Engines 2-7 exist only on NBIO 7.4 chips (Arcturus, Aldebaran): SDMA0 + engine + 4, Aldebaran engine 4 at SDMA0 + engine + 5.
  if (family_ != NbioFamily::kNbio74) [[unlikely]] return {};
  if (chip_ == Chip::kAldebaran && engine == 4) return kSdma0DoorbellRange + engine + 5;
  return kSdma0DoorbellRange + engine + 4;
}

NbioStatus AmdGfx9Nbio::write_range(uint32_t index, uint32_t dword_offset, uint32_t size) {
  if (size == 0) {
    kernel::ScopedMutex guard(mutex_);
    (void)mmio_.update(word(index), kRangeSizeMask, 0);
    return NbioStatus::kOk;
  }
  if (dword_offset > (kRangeOffsetMask >> kRangeOffsetShift) || size > (kRangeSizeMask >> kRangeSizeShift)) [[unlikely]] {
    return NbioStatus::kBadValue;
  }
  kernel::ScopedMutex guard(mutex_);
  (void)mmio_.update(word(index), kRangeOffsetMask | kRangeSizeMask, dword_offset << kRangeOffsetShift | size << kRangeSizeShift);
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::set_sdma_doorbell_range(uint32_t engine, uint32_t dword_offset, uint32_t size) {
  const Optional<uint32_t> index = sdma_doorbell_range_index(engine);
  if (!index) [[unlikely]] return NbioStatus::kAbsent;
  return write_range(*index, dword_offset, size);
}

NbioStatus AmdGfx9Nbio::program_sdma_doorbell_ranges() {
  if (virtual_function_) return NbioStatus::kOk;   // the host programs the ranges (7.1 step 4)
  const DoorbellIndices d = doorbell_indices(chip_);
  // Check every engine before the first write, so a failure leaves the ranges as they were.
  for (uint32_t engine = 0; engine < d.sdma_count; ++engine) {
    if (!sdma_doorbell_range_index(engine)) [[unlikely]] return NbioStatus::kAbsent;
    if (doorbell_dword(d.sdma_engine[engine]) > (kRangeOffsetMask >> kRangeOffsetShift)) [[unlikely]] return NbioStatus::kBadValue;
  }
  for (uint32_t engine = 0; engine < d.sdma_count; ++engine) {
    const NbioStatus status = set_sdma_doorbell_range(engine, doorbell_dword(d.sdma_engine[engine]), d.sdma_range_size);
    if (status != NbioStatus::kOk) [[unlikely]] return status;
  }
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::set_ih_doorbell_range(uint32_t ih_doorbell_index, bool enable) {
  if (virtual_function_) return NbioStatus::kOk;   // 14.2 step 5: not on a VF
  if (!enable) return write_range(kIhDoorbellRange, 0, 0);
  return write_range(kIhDoorbellRange, doorbell_dword(ih_doorbell_index), ih_doorbell_range_size(chip_));
}

NbioStatus AmdGfx9Nbio::set_mmsch_doorbell_range(uint32_t instance, uint32_t dword_offset, uint32_t size) {
  if (family_ == NbioFamily::kNbio61) [[unlikely]] return NbioStatus::kAbsent;
  if (instance == 0) return write_range(kMmsch0DoorbellRange, dword_offset, size);
  if (instance != 1 || family_ != NbioFamily::kNbio74) [[unlikely]] return NbioStatus::kAbsent;
  return write_range(chip_ == Chip::kAldebaran ? kMmsch1DoorbellRangeAldebaran : kMmsch1DoorbellRange, dword_offset, size);
}

NbioStatus AmdGfx9Nbio::set_selfring_aperture(bool enable, uint64_t doorbell_bus_address) {
  if (family_ == NbioFamily::kNbio70) [[unlikely]] return NbioStatus::kAbsent;   // no self-ring on NBIO 7.0 (7.1 step 6)
  kernel::ScopedMutex guard(mutex_);
  if (!enable) {
    mmio_.write(word(kSelfringCntl), 0);
    return NbioStatus::kOk;
  }
  mmio_.write(word(kSelfringBaseLow), static_cast<uint32_t>(doorbell_bus_address));
  mmio_.write(word(kSelfringBaseHigh), static_cast<uint32_t>(doorbell_bus_address >> 32));
  mmio_.write(word(kSelfringCntl), kSelfringCntlEn | kSelfringCntlMode | (0u << kSelfringCntlSizeShift));
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::program_interrupt_control(uint64_t dummy_page_bus_address) {
  if ((dummy_page_bus_address & 0xFF) != 0 || (dummy_page_bus_address >> 40) != 0) [[unlikely]] return NbioStatus::kBadValue;
  kernel::ScopedMutex guard(mutex_);
  mmio_.write(word(kInterruptCntl2), static_cast<uint32_t>(dummy_page_bus_address >> 8));
  (void)mmio_.update(word(kInterruptCntl), kInterruptCntlIhDummyRdOverride | kInterruptCntlIhReqNonsnoopEn, 0);
  return NbioStatus::kOk;
}

void AmdGfx9Nbio::hdp_flush() {
  if (hdp_remapped_) {
    mmio_.write(kHdpRemapByte / 4, 0);
  } else {
    mmio_.write(word(kHdpMemCoherencyFlushCntl), 0);
  }
  (void)mmio_.read(word(kConfigMemsize));   // posting read
}

uint32_t AmdGfx9Nbio::config_memsize_mib() { return mmio_.read(word(kConfigMemsize)); }

void AmdGfx9Nbio::set_fb_access(bool enable) { mmio_.write(word(kBifFbEn), enable ? (kFbReadEn | kFbWriteEn) : 0); }

uint32_t AmdGfx9Nbio::doorbell_int_cntl_index() const {
  return chip_ == Chip::kAldebaran ? kBifDoorbellIntCntlAldebaran : kBifDoorbellIntCntl;
}

NbioStatus AmdGfx9Nbio::set_doorbell_interrupt(bool enable) {
  if (family_ != NbioFamily::kNbio74) [[unlikely]] return NbioStatus::kAbsent;
  kernel::ScopedMutex guard(mutex_);
  // Read-modify-write without touching the write-one-to-clear status bits: the CLEAR bits are written as 0.
  const uint32_t w = word(doorbell_int_cntl_index());
  const uint32_t old = mmio_.read(w);
  uint32_t value = old & ~kDoorbellIntClearBits;
  value = enable ? value & ~kDoorbellIntDisable : value | kDoorbellIntDisable;
  mmio_.write(w, value);
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::select_ras_interrupt_vector() {
  if (family_ != NbioFamily::kNbio74) [[unlikely]] return NbioStatus::kAbsent;
  if (virtual_function_) [[unlikely]] return NbioStatus::kVirtualFunction;
  kernel::ScopedMutex guard(mutex_);
  (void)mmio_.update(word(chip_ == Chip::kAldebaran ? kBifIntrCntlAldebaran : kBifIntrCntl), kBifIntrCntlRasVecSel, 0);
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::query_ras_errors(NbioRasCounts* counts) {
  if (family_ != NbioFamily::kNbio74) [[unlikely]] return NbioStatus::kAbsent;
  if (virtual_function_) [[unlikely]] return NbioStatus::kVirtualFunction;
  const bool aldebaran = chip_ == Chip::kAldebaran;
  const uint32_t global_address = aldebaran ? kSmnRasGlobalStatusLoAldebaran : kSmnRasGlobalStatusLo;
  const uint32_t parity_address = aldebaran ? kSmnParityErrorStatusUncorrGrp2Aldebaran : kSmnParityErrorStatusUncorrGrp2;
  kernel::ScopedMutex guard(mutex_);
  uint32_t global = 0, parity = 0;
  if (!mmio_.pcie_read(global_address, &global) || !mmio_.pcie_read(parity_address, &parity)) [[unlikely]] return NbioStatus::kSmnFailed;
  if (global == kDeadValue) [[unlikely]] return NbioStatus::kSmnFailed;   // a device that fell off the bus: nothing to count
  counts->correctable += (global & kRasGlobalParityErrCorr) != 0;
  counts->uncorrectable += (global & kRasGlobalParityErrFatal) != 0;
  constexpr uint32_t kAny = kRasGlobalParityErrCorr | kRasGlobalParityErrNonFatal | kRasGlobalParityErrFatal;
  if ((global & kAny) == 0) return NbioStatus::kOk;
  uint32_t central = 0;
  if (!mmio_.pcie_read(kSmnBiflRasCentralStatus, &central)) [[unlikely]] return NbioStatus::kSmnFailed;
  if (!mmio_.pcie_write(global_address, global)) [[unlikely]] return NbioStatus::kSmnFailed;   // write back to clear
  if ((global & kRasGlobalParityErrFatal) && !mmio_.pcie_write(parity_address, parity)) [[unlikely]] return NbioStatus::kSmnFailed;
  if (central & kBiflRasContllerIntrRecv) {
    if (!mmio_.pcie_write(kSmnBiflRasCentralStatus, central)) [[unlikely]] return NbioStatus::kSmnFailed;
    if (!smn_update_if_changed(kSmnIohcInterruptEoi, kIohcInterruptEoiSmiEoi, kIohcInterruptEoiSmiEoi)) [[unlikely]] {
      return NbioStatus::kSmnFailed;
    }
  }
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::handle_ras_interrupt(NbioRasCounts* counts, NbioRasEvents* events) {
  *events = NbioRasEvents();
  if (family_ != NbioFamily::kNbio74) [[unlikely]] return NbioStatus::kAbsent;
  if (virtual_function_) [[unlikely]] return NbioStatus::kVirtualFunction;
  const uint32_t w = word(doorbell_int_cntl_index());
  {
    kernel::ScopedMutex guard(mutex_);
    const uint32_t status = mmio_.read(w);
    if (status == kDeadValue) [[unlikely]] return NbioStatus::kSmnFailed;
    const uint32_t keep = status & ~kDoorbellIntClearBits;
    if (status & kDoorbellIntRasCntlrStatus) {
      mmio_.write(w, keep | kDoorbellIntRasCntlrClear);
      events->controller = true;
    }
    if (status & kDoorbellIntRasAthubStatus) {
      mmio_.write(w, keep | kDoorbellIntRasAthubClear);
      events->athub = true;
    }
  }
  if (events->controller) return query_ras_errors(counts);
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::set_medium_grain_clock_gating(bool enable) {
  if (family_ != NbioFamily::kNbio61) [[unlikely]] return NbioStatus::kAbsent;
  const bool on = enable && (clock_gating_flags(chip_) & kCgBifMgcg) != 0;
  kernel::ScopedMutex guard(mutex_);
  if (!smn_update_if_changed(kSmnCpmControl, kCpmControlGateBits, on ? kCpmControlGateBits : 0)) [[unlikely]] return NbioStatus::kSmnFailed;
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::set_light_sleep(bool enable) {
  if (family_ != NbioFamily::kNbio61) [[unlikely]] return NbioStatus::kAbsent;
  const bool on = enable && (clock_gating_flags(chip_) & kCgBifLs) != 0;
  kernel::ScopedMutex guard(mutex_);
  if (!smn_update_if_changed(kSmnPcieCntl2, kPcieCntl2LsBits, on ? kPcieCntl2LsBits : 0)) [[unlikely]] return NbioStatus::kSmnFailed;
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::hw_init(const NbioInitParams& params) {
  const NbioStatus init = init_registers();
  if (init != NbioStatus::kOk) [[unlikely]] return init;
  remap_hdp(params.cpu_page_bytes);
  enable_doorbell_aperture(true);
  const NbioStatus ranges = program_sdma_doorbell_ranges();
  if (ranges != NbioStatus::kOk) [[unlikely]] {
    enable_doorbell_aperture(false);
    return ranges;
  }
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::hw_fini() {
  enable_doorbell_aperture(false);
  if (family_ != NbioFamily::kNbio70) {
    const NbioStatus selfring = set_selfring_aperture(false, 0);
    if (selfring != NbioStatus::kOk) [[unlikely]] return selfring;
  }
  return NbioStatus::kOk;
}

NbioStatus AmdGfx9Nbio::resume(const NbioInitParams& params, bool aborted_s3, const Identity& identity, INbioAsicReset* reset,
                               bool* reset_performed) {
  *reset_performed = false;
  if (aborted_s3 && asic_reset_performed(identity, true)) {
    if (!reset || !reset->reset_asic()) [[unlikely]] return NbioStatus::kResetFailed;
    *reset_performed = true;
  }
  return hw_init(params);
}

}  // namespace hardware::amd_gfx9
