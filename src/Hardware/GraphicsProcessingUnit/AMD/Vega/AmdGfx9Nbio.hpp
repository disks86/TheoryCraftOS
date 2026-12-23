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

// The common block (NBIO) of the GFX9 chips, docs/Hardware/AMD/Vega.md 7.1 and 7.1a, with the NBIO parts of 10.4 (HDP flush), 15.2
// (NBIO 6.1 medium-grain clock gating and light sleep) and 15.6 (aborted-S3 resume, the doorbell interrupt around a BACO reset):
//   - the per-version init registers (NBIO 6.1 SMN PCIE_CONFIG_CNTL / PCIE_CI_CNTL, NBIO 7.4.4 BACO_CNTL);
//   - the HDP flush remap into the register BAR's last page, the doorbell aperture, the SDMA / IH / MMSCH doorbell ranges, the
//     self-ring aperture, the IH interrupt control;
//   - the NBIO 7.4 registers of 7.1a (BIF_FB_EN, BIF_DOORBELL_INT_CNTL, BIF_INTR_CNTL, GPU_HDP_FLUSH_REQ/DONE) and the PCIE_BIF RAS
//     error counting and interrupt path without the BIF ring;
//   - hw_init / fini / suspend / resume of the common block in the order of 7.1.
//
// Three NBIO programming families serve the chips (1.3, 7.1): the NBIO 6.1 code (NBIO 6.1.0 Vega 10, 6.2.0 Vega 12), the NBIO 7.0 code
// (7.0.0 Raven, 7.0.1 Raven2 / Picasso, 2.5.0 Renoir / Green Sardine) and the NBIO 7.4 code (7.4.0 Vega 20, 7.4.1 Arcturus, 7.4.4
// Aldebaran, which moves a few registers).
//
// The register indices are those of 7.1 / 7.1a, NBIO segment 2 (or segment 0 for the PCIE pair), checked against the NBIO sections of
// AmdgpuCore.Registers.md. AmdgpuCore's generic AmdCoreNbio is not used: its NBIO 6.1 / 7.0 / 7.4 layouts have no RCC_DOORBELL_APER_EN,
// no SDMA1 range on 7.4, no SDMA 2-7 ranges and none of the Aldebaran moves (status file, decision D6).
//
// Locking: one kernel::Mutex serializes the read-modify-writes of this block (BIF_DOORBELL_INT_CNTL is touched from the interrupt
// path's deferred part and from the reset path). SMN accesses go through AmdCoreMmio's PCIE pair, which sleeps on its own mutex, so
// every method here is for thread context; the RAS interrupt routine is meant for the deferred part of the interrupt path.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

enum class NbioFamily : uint8_t { kNbio61, kNbio70, kNbio74 };
NbioFamily nbio_family(Chip chip);

// NBIO segment 2 dword indices (7.1, 7.1a), and the SMN addresses of 7.1, 7.1a and 15.2.
namespace nbio_reg {
inline constexpr uint32_t kPcieIndex2 = 0x00E;                  // segment 0
inline constexpr uint32_t kPcieData2 = 0x00F;                   // segment 0
inline constexpr uint32_t kDoorbellAperEn = 0x0C0;              // RCC_DOORBELL_APER_EN (NBIO 6.1: RCC_PF_0_0_RCC_DOORBELL_APER_EN)
inline constexpr uint32_t kConfigMemsize = 0x0C3;               // RCC_CONFIG_MEMSIZE
inline constexpr uint32_t kInterruptCntl = 0x0F1;
inline constexpr uint32_t kInterruptCntl2 = 0x0F2;
inline constexpr uint32_t kSelfringBaseHigh = 0x0F3;            // (BIF_BX_PF0_)DOORBELL_SELFRING_GPA_APER_BASE_HIGH
inline constexpr uint32_t kSelfringBaseLow = 0x0F4;
inline constexpr uint32_t kSelfringCntl = 0x0F5;
inline constexpr uint32_t kHdpMemCoherencyFlushCntl = 0x0F7;    // the HDP flush register without a remap (10.4)
inline constexpr uint32_t kBifDoorbellIntCntl = 0x0FD;          // NBIO 7.4 (Aldebaran 0x0FE)
inline constexpr uint32_t kBifDoorbellIntCntlAldebaran = 0x0FE;
inline constexpr uint32_t kBifFbEn = 0x0FF;
inline constexpr uint32_t kBifIntrCntl = 0x100;                 // NBIO 7.4 (Aldebaran 0x101)
inline constexpr uint32_t kBifIntrCntlAldebaran = 0x101;
inline constexpr uint32_t kGpuHdpFlushReq = 0x106;
inline constexpr uint32_t kGpuHdpFlushDone = 0x107;
inline constexpr uint32_t kBacoCntl = 0x10B;                    // NBIO 7.4
inline constexpr uint32_t kRemapHdpMemFlushCntl = 0x12D;
inline constexpr uint32_t kRemapHdpRegFlushCntl = 0x12E;
inline constexpr uint32_t kSdma0DoorbellRange = 0x1D0;
inline constexpr uint32_t kSdma1DoorbellRange = 0x1D1;
inline constexpr uint32_t kIhDoorbellRange = 0x1D2;
inline constexpr uint32_t kMmsch0DoorbellRange = 0x1D3;
inline constexpr uint32_t kMmsch1DoorbellRange = 0x1DC;         // NBIO 7.4 (Aldebaran 0x1D8)
inline constexpr uint32_t kMmsch1DoorbellRangeAldebaran = 0x1D8;

// Fields.
inline constexpr uint32_t kDoorbellAperEnBit = 1u << 0;
inline constexpr uint32_t kInterruptCntlIhDummyRdOverride = 1u << 0;
inline constexpr uint32_t kInterruptCntlIhReqNonsnoopEn = 1u << 3;
inline constexpr uint32_t kSelfringCntlEn = 1u << 0;
inline constexpr uint32_t kSelfringCntlMode = 1u << 1;
inline constexpr uint32_t kSelfringCntlSizeShift = 8;
inline constexpr uint32_t kRangeOffsetShift = 2;                // OFFSET [11:2]
inline constexpr uint32_t kRangeOffsetMask = 0x3FFu << 2;
inline constexpr uint32_t kRangeSizeShift = 16;                 // SIZE [20:16]
inline constexpr uint32_t kRangeSizeMask = 0x1Fu << 16;
inline constexpr uint32_t kRemapAddressMask = 0x7FFFCu;         // ADDRESS [18:2]: byte-address bits 18:2
inline constexpr uint32_t kFbReadEn = 1u << 0;
inline constexpr uint32_t kFbWriteEn = 1u << 1;
inline constexpr uint32_t kDoorbellIntRasCntlrStatus = 1u << 1;
inline constexpr uint32_t kDoorbellIntRasAthubStatus = 1u << 2;
inline constexpr uint32_t kDoorbellIntDoorbellClear = 1u << 16;
inline constexpr uint32_t kDoorbellIntRasCntlrClear = 1u << 17;
inline constexpr uint32_t kDoorbellIntRasAthubClear = 1u << 18;
// The write-one-to-clear bits, written as 0 by every read-modify-write that does not mean to clear.
inline constexpr uint32_t kDoorbellIntClearBits = kDoorbellIntDoorbellClear | kDoorbellIntRasCntlrClear | kDoorbellIntRasAthubClear;
inline constexpr uint32_t kDoorbellIntDisable = 1u << 24;
inline constexpr uint32_t kDoorbellIntRasCntlrDisable = 1u << 25;
inline constexpr uint32_t kDoorbellIntRasAthubDisable = 1u << 26;
inline constexpr uint32_t kBifIntrCntlRasVecSel = 1u << 0;
inline constexpr uint32_t kBacoEn = 1u << 0;
inline constexpr uint32_t kBacoDummyEn = 1u << 2;
// GPU_HDP_FLUSH_REQ / DONE (10.4): CPn = bit n (0-9), SDMA0 = bit 10, SDMA1 = bit 11; bits 12-20 are the firmware's (7.1a).
inline constexpr uint32_t kHdpFlushCp0 = 0;
inline constexpr uint32_t kHdpFlushCp2 = 2;
inline constexpr uint32_t kHdpFlushCp9 = 9;
inline constexpr uint32_t kHdpFlushSdma0 = 10;

// SMN.
inline constexpr uint32_t kSmnPcieConfigCntl = 0x11180044;      // NBIO 6.1
inline constexpr uint32_t kPcieConfigCntlCiSwusMaxReadRequestSizeMode = 1u << 27;
inline constexpr uint32_t kPcieConfigCntlCiSwusMaxReadRequestSizePriv = 1u << 28;
inline constexpr uint32_t kSmnPcieCiCntl = 0x11180080;          // NBIO 6.1
inline constexpr uint32_t kPcieCiCntlCiSlvOrderingDis = 1u << 8;
inline constexpr uint32_t kSmnCpmControl = 0x11180460;          // NBIO 6.1 (15.2)
inline constexpr uint32_t kCpmControlGateBits = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8);
inline constexpr uint32_t kSmnPcieCntl2 = 0x11180070;           // NBIO 6.1 (15.2)
inline constexpr uint32_t kPcieCntl2LsBits = (1u << 16) | (1u << 18) | (1u << 19);
inline constexpr uint32_t kSmnRasGlobalStatusLo = 0x13A20020;   // NBIO 7.4 (Aldebaran 0x13B20020)
inline constexpr uint32_t kSmnRasGlobalStatusLoAldebaran = 0x13B20020;
inline constexpr uint32_t kSmnParityErrorStatusUncorrGrp2 = 0x13A20030;   // Aldebaran 0x13B20030
inline constexpr uint32_t kSmnParityErrorStatusUncorrGrp2Aldebaran = 0x13B20030;
inline constexpr uint32_t kSmnBiflRasCentralStatus = 0x10139040;
inline constexpr uint32_t kSmnIohcInterruptEoi = 0x13A10120;
inline constexpr uint32_t kRasGlobalParityErrCorr = 1u << 0;
inline constexpr uint32_t kRasGlobalParityErrNonFatal = 1u << 1;
inline constexpr uint32_t kRasGlobalParityErrFatal = 1u << 2;
inline constexpr uint32_t kBiflRasContllerIntrRecv = 1u << 30;
inline constexpr uint32_t kIohcInterruptEoiSmiEoi = 1u << 0;
}  // namespace nbio_reg

// 7.1 step 2: the HDP flush remap offset in the register BAR (0x80000 minus one 4 KiB page).
inline constexpr uint32_t kHdpRemapByte = 0x7F000;
inline constexpr uint32_t kHdpRemapPageBytes = 4096;

enum class NbioStatus : uint8_t {
  kOk,
  kAbsent,            // this NBIO version has no such register or step
  kBadValue,          // a value that does not fit its field (doorbell offset, size, dummy page address)
  kSmnFailed,         // the PCIE index/data pair could not be used, or the device answers all-ones
  kVirtualFunction,   // a bare-metal-only operation on a VF
  kResetFailed,       // the aborted-S3 reset of resume failed (15.6)
};

// 10.4: whether HDP flushes and invalidates are emitted at all: not on an x86-64 APU (unless passed through to a VM), not on a GPU
// attached to the CPU over XGMI.
bool hdp_flush_needed(Chip chip, bool x86_64, bool passed_through, bool cpu_attached_xgmi);

// 10.4: the GPU_HDP_FLUSH_REQ/DONE bit a ring waits on. Empty for a pipe outside the bit layout, and for SDMA engines 2 and up, whose
// bit (SDMA0 << engine) would fall in the bits 12-20 that 7.1a reserves for the firmware (status file, gap G-HDPSDMA).
enum class HdpFlushClient : uint8_t { kGraphics, kCompute, kKiq, kSdma };
Optional<uint32_t> hdp_flush_bit(HdpFlushClient client, uint32_t pipe_or_engine);

// PCIE_BIF RAS error counts (7.1a).
struct NbioRasCounts {
  uint32_t correctable = 0;
  uint32_t uncorrectable = 0;
};
// What the RAS interrupt routine found (7.1a step 4): either event goes to the global RAS handler as a fatal error.
struct NbioRasEvents {
  bool controller = false;     // RAS_CNTLR_INTERRUPT_STATUS was set (and cleared)
  bool athub = false;          // RAS_ATHUB_ERR_EVENT_INTERRUPT_STATUS was set (and cleared)
  bool fatal() const { return controller || athub; }
};

// The parameters of the common block's hw_init (7.1 steps 1-4) and late init (step 6).
struct NbioInitParams {
  uint32_t cpu_page_bytes = 4096;          // the HDP remap is set up only with 4 KiB CPU pages (7.1 step 2)
};

// The ASIC reset the aborted-S3 resume needs (15.6). Mode 1 / mode 2 / BACO come from the reset owner (AmdgpuCore and FirmwarePspSmu).
class INbioAsicReset {
 public:
  [[nodiscard]] virtual bool reset_asic() = 0;

 protected:
  constexpr INbioAsicReset() = default;
  ~INbioAsicReset() = default;
};

class AmdGfx9Nbio {
 public:
  AmdGfx9Nbio(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, bool virtual_function)
      : mmio_(mmio), chip_(chip), family_(nbio_family(chip)), nbio2_(bases.nbio[2]), nbio0_(bases.nbio[0]),
        virtual_function_(virtual_function) {}
  AmdGfx9Nbio(const AmdGfx9Nbio&) = delete;
  AmdGfx9Nbio& operator=(const AmdGfx9Nbio&) = delete;

  NbioFamily family() const { return family_; }
  Chip chip() const { return chip_; }
  // Dword address of an NBIO segment 2 register.
  uint32_t word(uint32_t index) const { return nbio2_ + index; }

  // 7.1 step 1: the version's init registers. NBIO 6.1: PCIE_CONFIG_CNTL bits 27/28 and PCIE_CI_CNTL bit 8 over SMN, each written back
  // only when it changed. NBIO 7.4.4 (not on a VF): BACO_CNTL.BACO_EN and BACO_DUMMY_EN cleared when either is set. Others: nothing.
  [[nodiscard]] NbioStatus init_registers();
  // 7.1 step 2: REMAP_HDP_MEM_FLUSH_CNTL = 0x7F000, REMAP_HDP_REG_FLUSH_CNTL = 0x7F004 on bare metal with 4 KiB CPU pages. Otherwise
  // nothing is written and hdp_remapped() stays false (10.4 then uses HDP_MEM_COHERENCY_FLUSH_CNTL).
  void remap_hdp(uint32_t cpu_page_bytes);
  bool hdp_remapped() const { return hdp_remapped_; }
  // 7.1 step 3 (and fini): RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN.
  void enable_doorbell_aperture(bool enable);
  // 7.1 step 4: one SDMA engine's BIF_SDMAi_DOORBELL_RANGE, OFFSET = dword doorbell, SIZE = dwords (0 disables). kAbsent for an
  // engine the chip does not have or whose register the NBIO version lacks.
  [[nodiscard]] NbioStatus set_sdma_doorbell_range(uint32_t engine, uint32_t dword_offset, uint32_t size);
  // 7.1 step 4 for every engine of the chip, from the doorbell layout of 4.3 (SIZE 4 or 20). Writes nothing on a VF (the host does it).
  [[nodiscard]] NbioStatus program_sdma_doorbell_ranges();
  // The register index of an SDMA engine's range (7.1 step 4, 7.1a); empty when there is none.
  Optional<uint32_t> sdma_doorbell_range_index(uint32_t engine) const;
  // 7.1 step 5 / 14.2 step 5: BIF_IH_DOORBELL_RANGE, OFFSET = IH doorbell << 1, SIZE per NBIO version; disable writes SIZE 0. Writes
  // nothing on a VF.
  [[nodiscard]] NbioStatus set_ih_doorbell_range(uint32_t ih_doorbell_index, bool enable);
  // 7.1a: BIF_MMSCH0/1_DOORBELL_RANGE (VCN instance 0/1 doorbells). MMSCH0 on NBIO 7.0 and 7.4, MMSCH1 on NBIO 7.4; NBIO 6.1 lists
  // neither (kAbsent).
  [[nodiscard]] NbioStatus set_mmsch_doorbell_range(uint32_t instance, uint32_t dword_offset, uint32_t size);
  // 7.1 step 6: the self-ring aperture (NBIO 6.1 and 7.4; kAbsent on 7.0). Enable writes LOW, HIGH, then CNTL = EN | MODE (SIZE 0);
  // disable writes CNTL = 0.
  [[nodiscard]] NbioStatus set_selfring_aperture(bool enable, uint64_t doorbell_bus_address);
  // 14.2 step 2 / 7.1a: INTERRUPT_CNTL2 = dummy page >> 8; INTERRUPT_CNTL IH_DUMMY_RD_OVERRIDE and IH_REQ_NONSNOOP_EN cleared. The page
  // must be 256-byte aligned and below 2^40.
  [[nodiscard]] NbioStatus program_interrupt_control(uint64_t dummy_page_bus_address);

  // 10.4: the MMIO HDP flush: 0 to the remapped register (or HDP_MEM_COHERENCY_FLUSH_CNTL without a remap), then the posting read of
  // RCC_CONFIG_MEMSIZE. (A VF tries the KIQ first; that path belongs to the KIQ owner.)
  void hdp_flush();
  // The byte offsets of GPU_HDP_FLUSH_REQ / DONE for the ring packets of 10.4.
  uint32_t hdp_flush_req_byte() const { return 4 * word(nbio_reg::kGpuHdpFlushReq); }
  uint32_t hdp_flush_done_byte() const { return 4 * word(nbio_reg::kGpuHdpFlushDone); }
  // RCC_CONFIG_MEMSIZE (MiB).
  uint32_t config_memsize_mib();

  // 7.1a: BIF_FB_EN = 0x3 (CPU access to VRAM) or 0.
  void set_fb_access(bool enable);
  // 7.1a / 15.6: BIF_DOORBELL_INT_CNTL.DOORBELL_INTERRUPT_DISABLE (NBIO 7.4; kAbsent otherwise).
  [[nodiscard]] NbioStatus set_doorbell_interrupt(bool enable);
  // 7.1a: BIF_INTR_CNTL.RAS_INTR_VEC_SEL = 0 (vector 1) on bare metal (NBIO 7.4).
  [[nodiscard]] NbioStatus select_ras_interrupt_vector();

  // 7.1a PCIE_BIF RAS (NBIO 7.4, bare metal): steps 1-3; adds to `counts`.
  [[nodiscard]] NbioStatus query_ras_errors(NbioRasCounts* counts);
  // 7.1a step 4: the interrupt path without the BIF ring. Clears the status bits it finds, counts on a controller interrupt, and says
  // which events must go to the global RAS handler.
  [[nodiscard]] NbioStatus handle_ras_interrupt(NbioRasCounts* counts, NbioRasEvents* events);

  // 15.2: NBIO 6.1 medium-grain clock gating (CPM_CONTROL) and light sleep (PCIE_CNTL2), each written back only when it changed.
  // Only applied when the chip's clock-gating flags include BIF MGCG / BIF LS; kAbsent on NBIO 7.0 and 7.4, whose BIF gating the
  // document does not describe (gap G-BIFCG).
  [[nodiscard]] NbioStatus set_medium_grain_clock_gating(bool enable);
  [[nodiscard]] NbioStatus set_light_sleep(bool enable);

  // 7.1 steps 1-4 in order (hw_init of the common block). The IH range (step 5) is set by IH init, the self-ring (step 6) by late init.
  [[nodiscard]] NbioStatus hw_init(const NbioInitParams& params);
  // 7.1 last paragraph: hw_fini and suspend disable the doorbell aperture and the self-ring aperture.
  [[nodiscard]] NbioStatus hw_fini();
  [[nodiscard]] NbioStatus suspend() { return hw_fini(); }
  // 7.1 / 15.6: resume. After an aborted suspend to RAM the ASIC is reset first (when 15.6 lets the part be reset), then hw_init.
  // `reset_performed` says whether the reset ran.
  [[nodiscard]] NbioStatus resume(const NbioInitParams& params, bool aborted_s3, const Identity& identity, INbioAsicReset* reset,
                                  bool* reset_performed);

 private:
  [[nodiscard]] bool smn_update_if_changed(uint32_t address, uint32_t mask, uint32_t value);
  [[nodiscard]] NbioStatus write_range(uint32_t index, uint32_t dword_offset, uint32_t size);
  uint32_t doorbell_int_cntl_index() const;

  amd_core::AmdCoreMmio& mmio_;
  Chip chip_;
  NbioFamily family_;
  uint32_t nbio2_;
  uint32_t nbio0_;
  bool virtual_function_;
  bool hdp_remapped_ = false;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_gfx9
