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

// The NBIO side of a GC 11 part (Navi3x.md sections 4, 6, 7.2, 15.1, 15.5): the registers of each NBIO programming model resolved from the
// generated header, the index/data pairs for registers beyond the register BAR (the PCIe pair and the PCIe-port pair per model, DIDT, SMN),
// the common soc21 init (ASPM on NBIO 4.3, the per-model strap and request-size writes, the HDP remap, the doorbell aperture, the late
// self-ring aperture, the "reset before init" check), the doorbell routing of every client (S2A entries or GDC0 ranges), the HDP flush from
// the CPU and on a ring, the VRAM size register, and the doorbell setup of the kernel rings (4.1, 6).
//
// The register accesses go through amd_core::AmdCoreMmio, which owns the index/data pairs and their locks. Every programming call resolves
// all registers it writes before its first write, so a call that fails (an absent register, a value that does not fit its field, an NBIO
// model whose indices the document does not give) has written nothing.
//
// Locking: the init and routing calls run on the device's bring-up thread. hdp_flush() may be called from any thread (one register write,
// with the pair lock of AmdCoreMmio where the register is indirect).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

enum class NbioStatus : uint8_t {
  kOk,
  kAbsent,          // the model has no such register, or its index is not given (Open gaps), or it is out of reach
  kBadValue,        // a value does not fit its field, or an address is misaligned
  kNotApplicable,   // nothing to do on this model or in this configuration (an ordinary outcome)
  kTimeout,
};
const char* nbio_status_name(NbioStatus status);

// A register that the model does not have.
inline constexpr reg::Reg kNoRegister{0xFF, 0};
constexpr bool present(reg::Reg r) { return r.segment != 0xFF; }

// The registers of one NBIO programming model (kNoRegister where it has none or where the document gives no index).
struct NbioRegisters {
  reg::Reg pcie_index, pcie_data;   // the pair for registers beyond the register BAR (6)
  reg::Reg port_index, port_data;   // the "PCIe port" pair: the GDC0 doorbell ranges of the 7.7 / 7.11 model (6, 15.1)
  reg::Reg strap0, memsize, doorbell_aper_en;
  reg::Reg selfring_low, selfring_high, selfring_cntl;
  reg::Reg remap_mem_flush, remap_reg_flush;
  reg::Reg hdp_flush_req, hdp_flush_done, hdp_coherency_flush;
  reg::Reg interrupt_cntl, interrupt_cntl2;
  reg::Reg fb_en;
  reg::Reg epf2_strap2;   // STRAP_NO_SOFT_RESET_DEV0_F2 (NBIO 4.3, 7.11.4, 7.11.5)
  reg::Reg mst_ctrl3;     // CI_SWUS_MAX_READ_REQUEST_SIZE_MODE / _PRIV (7.7, 7.11.0 to 7.11.3)
  reg::Reg epf5_strap4;   // bit 23 cleared on 7.7.0 and 7.11.0 to 7.11.3
  reg::Reg s2a[6];        // S2A_DOORBELL_ENTRY_0..5_CTRL (S2A models)
  reg::Reg gdc_sdma0, gdc_ih, gdc_vcn0, gdc_vcn1, gdc_csdma, gdc_vpe, gdc_vpe1;   // GDC0_BIF_*_DOORBELL_RANGE (GDC0 model)
};
const NbioRegisters& nbio_registers(NbioModel model);

// S2A_DOORBELL_ENTRY_n_CTRL (15.1).
namespace s2a {
inline constexpr driver::RegisterField kEnable{0, 1}, kAwid{1, 5}, kFenceEnable{6, 1}, kRangeOffset{7, 10}, kRangeSize{17, 8},
    k64BitSupportDis{25, 1}, kNeedDeductRangeOffset{26, 1}, kAwaddr3128{28, 4};
// The two CP catch-all routes, written exactly (15.1; section 19): entry 0 AWID 3, entry 3 AWID 6, both address nibble 3.
inline constexpr uint32_t kCpEntry0 = 0x30000007, kCpEntry3 = 0x3000000D;
constexpr uint32_t entry(uint32_t awid, uint32_t offset, uint32_t size, uint32_t awaddr) {
  return static_cast<uint32_t>(kEnable.place(1) | kAwid.place(awid) | kRangeOffset.place(offset) | kRangeSize.place(size) |
                               kAwaddr3128.place(awaddr));
}
}  // namespace s2a

// The doorbell clients NBIO routes (15.1).
enum class DoorbellClient : uint8_t { kCp, kSdma, kIh, kVcn0, kVcn1, kVpe };

// The HDP flush bits of BIF_BX_PF*_GPU_HDP_FLUSH_REQ / _DONE (6): gfx rings CP0 << pipe, compute rings CP2 << pipe, SDMA SDMA0 << instance.
enum class HdpClient : uint8_t { kGfx, kCompute, kSdma };
[[nodiscard]] bool hdp_flush_bit(HdpClient client, uint32_t pipe_or_instance, uint32_t* bit);

// 6, 7.2 step 3: the register-BAR hole that the HDP flush controls are remapped into (the last 4 KiB page below 0x80000).
inline constexpr uint32_t kHdpRemapByte = 0x7F000;

struct CommonInitConfig {
  IpVersion nbio{};                 // the NBIO version from IP discovery (the revision tells 7.7.0 from 7.7.1, 7.11.x apart)
  bool discrete = false;
  bool aspm = false;                // ASPM wanted (and supported by the link)
  IpVersion pcie{};                 // the PCIe IP version (15.5 runs on 7.4.0 and 7.6.0 only)
  bool bridge_ltr = false;          // the upstream bridge has LTR enabled (7.2 step 1)
  bool sriov = false;               // a virtual function: no HDP remap (15.1)
  uint32_t cpu_page_bytes = 4096;   // the remap is used with 4 KiB pages only
};

// What decides the CPU HDP flush (AmdgpuCore.md 6.9, 15.1).
struct HdpFlushPolicy {
  bool remapped = false;            // the remap of 7.2 step 3 is in use
  bool skip = false;                // an x86-64 APU that is not passed through, or a part attached over XGMI: the aperture is not cached
};
enum class HdpResult : uint8_t { kFlushed, kNotNeeded, kFailed };

class AmdNavi3xNbio {
 public:
  // `bases` are the NBIO instance's segment bases (dwords) from the discovery table; `model` comes from nbio_model().
  AmdNavi3xNbio(amd_core::AmdCoreMmio& mmio, NbioModel model, ArrayView<const uint32_t> bases);
  AmdNavi3xNbio(const AmdNavi3xNbio&) = delete;
  AmdNavi3xNbio& operator=(const AmdNavi3xNbio&) = delete;

  NbioModel model() const { return model_; }
  const NbioRegisters& registers() const { return regs_; }
  amd_core::AmdCoreMmio& mmio() { return mmio_; }

  // B2: names the model's PCIe pair and port pair to AmdCoreMmio. kAbsent when the model's pair is not indexed (7.11.4): registers beyond
  // the register BAR are then refused instead of going through a wrong pair.
  [[nodiscard]] NbioStatus configure_indirect();
  bool indirect_ready() const { return indirect_ready_; }

  // The dword address of an NBIO register: segment base + index; false for an absent register, a segment without a base, an overflow, or
  // (without the indirect pair) a register beyond the register BAR.
  [[nodiscard]] bool word(reg::Reg r, uint32_t* out) const;
  // Plain access by resolved register. read() gives 0xFFFFFFFF for one that does not resolve; write() and update() then do nothing and
  // answer kAbsent.
  uint32_t read(reg::Reg r);
  [[nodiscard]] NbioStatus write(reg::Reg r, uint32_t value);
  [[nodiscard]] NbioStatus update(reg::Reg r, uint32_t mask, uint32_t value);
  // The PCIe-port space (GDC0 ranges): index 4 * (segment base + index) on the port pair.
  [[nodiscard]] NbioStatus port_read(reg::Reg r, uint32_t* value);
  [[nodiscard]] NbioStatus port_write(reg::Reg r, uint32_t value);
  // SMN addresses (the SMU's and PSP's spaces) through the PCIe pair: GC 11 has no SMC_IND pair (AmdgpuCore.md 5.3: CIK and VI only).
  [[nodiscard]] NbioStatus smn_read(uint32_t address, uint32_t* value);
  [[nodiscard]] NbioStatus smn_write(uint32_t address, uint32_t value);
  // 6, 15.6: DIDT_IND_INDEX / DIDT_IND_DATA (GC segment 1, 0x190C / 0x190D), under the pair's lock.
  uint32_t didt_read(uint32_t index);
  void didt_write(uint32_t index, uint32_t value);

  // --- 4 / 7.2 ------------------------------------------------------------------------------------------------------------------------
  // The STRAP0 value (device id, revision straps, silicon revision).
  [[nodiscard]] NbioStatus read_strap0(Strap0* out);
  // VRAM size in MiB (RCC_*_CONFIG_MEMSIZE). 0xFFFFFFFF while the chip is in reset or not back yet: reported as kNotApplicable.
  [[nodiscard]] NbioStatus memsize_mib(uint32_t* out);
  // 7.2 step 1 / 15.5: the NBIO 4.3 ASPM sequence when ASPM is wanted on a discrete part with PCIe IP 7.4.0 or 7.6.0 (kNotApplicable
  // otherwise). Step 7 (LTR) runs only when the bridge has LTR: TX_LTR_CNTL = 0x35EB, STRAP_LTR_IN_ASPML1_DIS cleared, LTR_EN set.
  [[nodiscard]] NbioStatus program_aspm(const CommonInitConfig& config);
  // 7.2 steps 1 to 4 in order (step 1 only on discrete parts with ASPM wanted). `policy` (optional) gets the HDP flush policy that results.
  [[nodiscard]] NbioStatus common_init(const CommonInitConfig& config, HdpFlushPolicy* policy = nullptr);
  // 7.2 step 2 alone (the per-model register init).
  [[nodiscard]] NbioStatus register_init(IpVersion nbio);
  // 7.2 step 3: REMAP_HDP_MEM_FLUSH_CNTL = hole, REMAP_HDP_REG_FLUSH_CNTL = hole + 4.
  [[nodiscard]] NbioStatus remap_hdp(uint32_t hole_byte = kHdpRemapByte);
  // 7.2 step 4.
  [[nodiscard]] NbioStatus enable_doorbell_aperture(bool enable);
  // 7.2 step 5 (late): the self-ring aperture at the doorbell BAR's bus address; disabling writes CNTL 0.
  [[nodiscard]] NbioStatus set_selfring_aperture(bool enable, uint64_t doorbell_bus_address);
  // 7.2 step 2: on APUs with SMU 15.0.0, FB_READ_EN and FB_WRITE_EN again after PrepareMp1ForUnload.
  [[nodiscard]] NbioStatus restore_fb_enable();
  // 7.2 step 6 (discrete only): the PSP boot loader has run when MP0_SMN_C2PMSG_81 (MP0 segment 0, word 0x91) reads non-zero. On resume
  // from S3 it is read twice 100 ms apart and a reset is needed when it changed. Empty when the register's word index would overflow
  // (an impossible segment base: the answer is unknown, not "no reset").
  [[nodiscard]] static Optional<bool> needs_reset_before_init(amd_core::AmdCoreMmio& mmio, uint32_t mp0_segment0_base, bool s3_resume,
                                                    driver::ITimeSource& time);
  static constexpr uint32_t kMp0C2pmsg81 = 0x0091;

  // --- 15.3 "Common blocks": NBIO clock gating ----------------------------------------------------------------------------------------
  // Medium grain (the chip's BIF MGCG flag): CPM_CONTROL LCLK_DYN_GATE, TXCLK_DYN_GATE, TXCLK_LCNT_GATE, TXCLK_REGS_GATE, TXCLK_PRBS_GATE
  // and REFCLK_REGS_GATE set when enabling, cleared when disabling; light sleep (BIF LS flag): PCIE_CNTL2.SLV_MEM_LS_EN likewise. NBIO
  // 4.3 and 7.7 use their named registers, 7.11.0 to 7.11.3 the BIF_BIF256_CI256_RC3X4_USB4 pair with the same bit positions (the
  // companion names no fields there: Open gaps). kNotApplicable without either flag and on NBIO 7.11.5 (no NBIO clock gating), kAbsent on
  // 7.11.4 (no index given) or when the registers are out of reach; nothing is written then.
  [[nodiscard]] NbioStatus set_clock_gating(const ChipInfo& chip, bool enable);

  // --- 15.1 doorbell routing ----------------------------------------------------------------------------------------------------------
  // The CP routes (7.3 step 11): S2A entries 0 and 3 = 0x30000007 / 0x3000000D. kNotApplicable on the GDC0 model (no CP range register).
  [[nodiscard]] NbioStatus route_cp();
  // SDMA: S2A entry 2 (AWID 0xE, offset = first SDMA slot, size 20 x instances, nibble 3) or GDC0_BIF_CSDMA_DOORBELL_RANGE. instances 0
  // disables the range.
  [[nodiscard]] NbioStatus route_sdma(uint32_t first_slot, uint32_t instances);
  // IH: S2A entry 1 (AWID 0, size ih_doorbell_range_size(), nibble 0) or GDC0_BIF_IH_DOORBELL_RANGE (size 2).
  [[nodiscard]] NbioStatus route_ih(uint32_t slot, bool enable);
  // VCN instance 0 / 1: S2A entry 4 / 5 (AWID 4 / 7, size 8, nibble 4 / 7; NBIF 6.3.1 has entry 4 only) or GDC0_BIF_VCN0/1_DOORBELL_RANGE.
  [[nodiscard]] NbioStatus route_vcn(uint32_t instance, uint32_t slot, bool enable);
  // VPE: S2A entry 5 on 7.11.5 (AWID 0xF, nibble 0xF; the size is the caller's) or GDC0_BIF_VPE_DOORBELL_RANGE.
  [[nodiscard]] NbioStatus route_vpe(uint32_t slot, uint32_t slots, bool enable);

  // --- 6 / 15.1 HDP ---------------------------------------------------------------------------------------------------------------------
  // The CPU flush: write 0 to the remapped HDP_MEM_FLUSH_CNTL (or, without the remap, to the model's HDP_MEM_COHERENCY_FLUSH_CNTL), then
  // read the VRAM size register back so that the write has landed. kNotNeeded where the policy skips it.
  [[nodiscard]] HdpResult hdp_flush(const HdpFlushPolicy& policy);
  // HDP 6 has no read-cache invalidate (AmdgpuCore.md 6.9: HDP 5.2, 6 and 7 need none): always kNotNeeded, nothing written.
  [[nodiscard]] static HdpResult hdp_invalidate() { return HdpResult::kNotNeeded; }
  // The flush on a ring: WAIT_REG_MEM "write, wait" on GPU_HDP_FLUSH_REQ / _DONE with the client's bit, poll interval 0x20. False (and
  // the writer refused) for an absent register or a bad client.
  [[nodiscard]] bool emit_hdp_flush(amd_core::AmdCorePm4Writer& writer, HdpClient client, uint32_t pipe);
  // SDMA: POLL_REGMEM with HDP_FLUSH on the same pair, reference = mask = SDMA0 << instance.
  [[nodiscard]] bool emit_hdp_flush(amd_core::AmdCoreSdmaWriter& writer, uint32_t instance);

 private:
  [[nodiscard]] NbioStatus s2a_write(uint32_t entry, uint32_t value, bool enable);
  [[nodiscard]] NbioStatus gdc_range(reg::Reg r, driver::RegisterField offset, driver::RegisterField size, uint32_t slot, uint32_t slots);

  amd_core::AmdCoreMmio& mmio_;
  NbioModel model_;
  const NbioRegisters& regs_;
  ArrayView<const uint32_t> bases_;
  bool indirect_ready_ = false;
};

// --- 4.1 / 6 the kernel rings' doorbells -------------------------------------------------------------------------------------------
enum class KernelRing : uint8_t { kGfx, kCompute, kMesScheduler, kMesKiq, kSdma };
// The ring configuration of kernel ring `n` (gfx 0..1, compute 0..7, SDMA instance 0..1; 0 for the MES rings): a 64-bit doorbell at the
// slot of 4.1 and a 64-bit write pointer; SDMA rings publish `wptr << 2` (AmdCoreRing does, from its SDMA type). False for `n` out of range.
[[nodiscard]] bool kernel_ring_config(KernelRing ring, uint32_t n, amd_core::RingConfig* out);
// The IH read-pointer doorbells (32-bit writes): ring 0, 1 and the retry CAM as 32-bit slots.
amd_core::IhDoorbells ih_doorbell_slots();

}  // namespace hardware::amd_navi3x
