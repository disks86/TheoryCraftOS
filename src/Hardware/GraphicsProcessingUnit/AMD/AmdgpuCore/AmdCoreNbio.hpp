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

// The NBIO programming the common code does (docs/Hardware/AMD/AmdgpuCore.md 7.6, with the HDP remap of 6.9), through the generated
// reg::NbioLayout of each NBIO/NBIF version of AmdgpuCore.Registers.md: the HDP flush remap, the doorbell aperture, the self-ring aperture,
// the per-block doorbell ranges (BIF_*_DOORBELL_RANGE, or the S2A doorbell entries of NBIO 4.3 / NBIF 6.3), and the interrupt control.
// ASPM, clock gating and LTR are per NBIO version and live in the per-generation documents.
//
// Every method resolves all registers it writes before its first write, so a call that fails (an absent register, bases that do not
// cover a segment, a value that does not fit its field) has written nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

// The layout of an NBIO (or NBIF) version: the register sections of AmdgpuCore.Registers.md by major.minor (NBIO 2.3, 4.3, 6.1, 7.0, 7.2,
// 7.4, 7.7, 7.11; NBIF 6.3). nullptr for a version the document has no registers for.
const reg::NbioLayout* nbio_layout(IpVersion nbio);
// The number of IH doorbells (7.6 step 4): 2 on NBIO 2.3, 7.0, 7.2, 7.7, 7.11 and 7.11.5, 6 on 6.1, 8 on 7.4 and 7.9 and on the S2A
// parts (NBIO 4.3, NBIF 6.3). 0 for a version the document does not give.
uint32_t nbio_ih_doorbell_count(IpVersion nbio);

enum class DoorbellRange : uint8_t { kSdma0, kSdma1, kIh, kMmsch0, kVcn0, kVcn1, kCsdma };
enum class NbioStatus : uint8_t { kOk, kAbsent, kBadValue };

class AmdCoreNbio {
 public:
  // `segment_bases` are the NBIO instance's segment bases from the discovery table.
  AmdCoreNbio(AmdCoreMmio& mmio, const reg::NbioLayout& layout, ArrayView<const uint32_t> segment_bases)
      : mmio_(mmio), layout_(layout), bases_(segment_bases) {}

  // 6.9 / 7.6 step 1: REMAP_HDP_MEM_FLUSH_CNTL = hole + 0, REMAP_HDP_REG_FLUSH_CNTL = hole + 4 (byte offsets in the register BAR).
  [[nodiscard]] NbioStatus remap_hdp(uint32_t hole_byte);
  // Step 2: RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN. kAbsent on versions without the register.
  [[nodiscard]] NbioStatus enable_doorbell_aperture(bool enable);
  // Step 3: the self-ring aperture at the doorbell BAR's bus address (EN 1, MODE 1, SIZE 0); disabling writes CNTL 0.
  [[nodiscard]] NbioStatus set_selfring_aperture(bool enable, uint64_t doorbell_bus_address);
  // Step 4: BIF_*_DOORBELL_RANGE with OFFSET = first slot and SIZE = slots (0 disables).
  [[nodiscard]] NbioStatus set_doorbell_range(DoorbellRange range, uint32_t first_slot, uint32_t slots);
  // Step 4 on the S2A parts: entry 1 for the IH (ENABLE 1, AWID 0, RANGE_OFFSET slot, RANGE_SIZE 8, AWADDR 0), entry 2 for SDMA instance 0
  // on NBIO 4.3 (ENABLE 1, AWID 0xE, RANGE_OFFSET, RANGE_SIZE, AWADDR 3). A size of 0 disables the entry (ENABLE 0, RANGE_SIZE 0).
  [[nodiscard]] NbioStatus set_s2a_ih(uint32_t slot, bool enable);
  [[nodiscard]] NbioStatus set_s2a_sdma0(uint32_t slot, uint32_t slots);
  // The IH range by whichever form the version has (S2A entry 1, or BIF_IH_DOORBELL_RANGE with `count` doorbells).
  [[nodiscard]] NbioStatus set_ih_doorbells(uint32_t slot, uint32_t count, bool enable);
  // Step 5: INTERRUPT_CNTL2 = dummy page bus address >> 8; INTERRUPT_CNTL: IH_DUMMY_RD_OVERRIDE and IH_REQ_NONSNOOP_EN cleared. The address
  // must be 256-byte aligned and below 2^40.
  [[nodiscard]] NbioStatus program_interrupt_control(uint64_t dummy_page_bus_address);
  // RCC_CONFIG_MEMSIZE as a dword index (for the HDP flush read-back and the MODE1 wait); reg::kAbsent when it does not resolve.
  uint32_t memsize_word() const;

  static constexpr uint32_t kS2aIhRangeSize = 8;
  static constexpr uint32_t kS2aSdmaAwid = 0xE;
  static constexpr uint32_t kS2aSdmaAwaddr = 3;

 private:
  [[nodiscard]] bool word(reg::Reg r, uint32_t* out) const;
  static bool fits(reg::Field f, uint32_t value) { return f.bits != 0 && (f.bits >= 32 || value < (uint32_t{1} << f.bits)); }
  struct S2aFields {
    reg::Field enable, awid, range_offset, range_size, awaddr;
  };
  NbioStatus s2a_entry(reg::Reg r, const S2aFields& f, uint32_t awid, uint32_t slot, uint32_t size, uint32_t awaddr, bool enable);

  AmdCoreMmio& mmio_;
  const reg::NbioLayout& layout_;
  ArrayView<const uint32_t> bases_;
};

}  // namespace hardware::amd_core
