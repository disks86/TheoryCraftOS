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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"

namespace hardware::amd_navi3x {

namespace {

namespace n43 = reg::nbio_4_3_0;
namespace n77 = reg::nbio_7_7_0;
namespace n711 = reg::nbio_7_11_0;
using driver::RegisterField;

constexpr reg::Reg N = kNoRegister;

constexpr NbioRegisters make_nbio43() {
  NbioRegisters r{};
  r.pcie_index = n43::BifBxPf0RsmuIndex::kRegister, r.pcie_data = n43::BifBxPf0RsmuData::kRegister;
  r.port_index = N, r.port_data = N;
  r.strap0 = n43::RccStrap0RccDev0Epf0Strap0::kRegister, r.memsize = n43::RccDev0Epf0RccConfigMemsize::kRegister;
  r.doorbell_aper_en = n43::RccDev0Epf0RccDoorbellAperEn::kRegister;
  r.selfring_low = n43::BifBxPf0DoorbellSelfringGpaAperBaseLow::kRegister;
  r.selfring_high = n43::BifBxPf0DoorbellSelfringGpaAperBaseHigh::kRegister;
  r.selfring_cntl = n43::BifBxPf0DoorbellSelfringGpaAperCntl::kRegister;
  r.remap_mem_flush = n43::BifBx0RemapHdpMemFlushCntl::kRegister, r.remap_reg_flush = n43::BifBx0RemapHdpRegFlushCntl::kRegister;
  r.hdp_flush_req = n43::BifBxPf0GpuHdpFlushReq::kRegister, r.hdp_flush_done = n43::BifBxPf0GpuHdpFlushDone::kRegister;
  r.hdp_coherency_flush = n43::BifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl::kRegister;
  r.interrupt_cntl = n43::BifBx0InterruptCntl::kRegister, r.interrupt_cntl2 = n43::BifBx0InterruptCntl2::kRegister;
  r.fb_en = n43::BifBx0BifFbEn::kRegister;
  r.epf2_strap2 = n43::RccDev0Epf2Strap2::kRegister;
  r.mst_ctrl3 = N, r.epf5_strap4 = N;
  r.s2a[0] = n43::S2aDoorbellEntry0Ctrl::kRegister, r.s2a[1] = n43::S2aDoorbellEntry1Ctrl::kRegister;
  r.s2a[2] = n43::S2aDoorbellEntry2Ctrl::kRegister, r.s2a[3] = n43::S2aDoorbellEntry3Ctrl::kRegister;
  r.s2a[4] = n43::S2aDoorbellEntry4Ctrl::kRegister, r.s2a[5] = n43::S2aDoorbellEntry5Ctrl::kRegister;
  r.gdc_sdma0 = N, r.gdc_ih = N, r.gdc_vcn0 = N, r.gdc_vcn1 = N, r.gdc_csdma = N, r.gdc_vpe = N, r.gdc_vpe1 = N;
  return r;
}

constexpr NbioRegisters make_nbio77() {
  NbioRegisters r{};
  r.pcie_index = n77::BifBx0PcieIndex2::kRegister, r.pcie_data = n77::BifBx0PcieData2::kRegister;
  r.port_index = n77::BifBxPf0RsmuIndex::kRegister, r.port_data = n77::BifBxPf0RsmuData::kRegister;
  r.strap0 = n77::RccStrap0RccDev0Epf0Strap0::kRegister, r.memsize = n77::RccDev0Epf00RccConfigMemsize::kRegister;
  r.doorbell_aper_en = n77::RccDev0Epf00RccDoorbellAperEn::kRegister;
  r.selfring_low = n77::BifBxPf0DoorbellSelfringGpaAperBaseLow::kRegister;
  r.selfring_high = n77::BifBxPf0DoorbellSelfringGpaAperBaseHigh::kRegister;
  r.selfring_cntl = n77::BifBxPf0DoorbellSelfringGpaAperCntl::kRegister;
  r.remap_mem_flush = n77::BifBx0RemapHdpMemFlushCntl::kRegister, r.remap_reg_flush = n77::BifBx0RemapHdpRegFlushCntl::kRegister;
  r.hdp_flush_req = n77::BifBxPf0GpuHdpFlushReq::kRegister, r.hdp_flush_done = n77::BifBxPf0GpuHdpFlushDone::kRegister;
  r.hdp_coherency_flush = n77::BifBxPf0HdpMemCoherencyFlushCntl::kRegister;
  r.interrupt_cntl = n77::BifBx1InterruptCntl::kRegister, r.interrupt_cntl2 = n77::BifBx1InterruptCntl2::kRegister;
  r.fb_en = n77::BifBx1BifFbEn::kRegister;
  r.epf2_strap2 = N;
  r.mst_ctrl3 = n77::Bif0PcieMstCtrl3::kRegister, r.epf5_strap4 = n77::RccDev0Epf5Strap4::kRegister;
  for (reg::Reg& e : r.s2a) e = N;
  r.gdc_sdma0 = n77::Gdc0BifSdma0DoorbellRange::kRegister, r.gdc_ih = n77::Gdc0BifIhDoorbellRange::kRegister;
  r.gdc_vcn0 = n77::Gdc0BifVcn0DoorbellRange::kRegister, r.gdc_vcn1 = N;
  r.gdc_csdma = n77::Gdc0BifCsdmaDoorbellRange::kRegister, r.gdc_vpe = N, r.gdc_vpe1 = N;
  return r;
}

constexpr NbioRegisters make_nbio711() {
  NbioRegisters r{};
  r.pcie_index = n711::BifBx1PcieIndex2::kRegister, r.pcie_data = n711::BifBx1PcieData2::kRegister;
  r.port_index = n711::BifBxPf1RsmuIndex::kRegister, r.port_data = n711::BifBxPf1RsmuData::kRegister;
  r.strap0 = n711::RccStrap1RccDev0Epf0Strap0::kRegister, r.memsize = n711::RccDev0Epf00RccConfigMemsize::kRegister;
  r.doorbell_aper_en = n711::RccDev0Epf00RccDoorbellAperEn::kRegister;
  r.selfring_low = n711::BifBxPf1DoorbellSelfringGpaAperBaseLow::kRegister;
  r.selfring_high = n711::BifBxPf1DoorbellSelfringGpaAperBaseHigh::kRegister;
  r.selfring_cntl = n711::BifBxPf1DoorbellSelfringGpaAperCntl::kRegister;
  r.remap_mem_flush = n711::BifBx0RemapHdpMemFlushCntl::kRegister, r.remap_reg_flush = n711::BifBx0RemapHdpRegFlushCntl::kRegister;
  r.hdp_flush_req = n711::BifBxPf1GpuHdpFlushReq::kRegister, r.hdp_flush_done = n711::BifBxPf1GpuHdpFlushDone::kRegister;
  r.hdp_coherency_flush = n711::BifBxPf1HdpMemCoherencyFlushCntl::kRegister;
  r.interrupt_cntl = n711::BifBx1InterruptCntl::kRegister, r.interrupt_cntl2 = n711::BifBx1InterruptCntl2::kRegister;
  r.fb_en = n711::BifBx1BifFbEn::kRegister;
  r.epf2_strap2 = N;
  r.mst_ctrl3 = n711::BifBif256Ci256Rc3x4Usb4PcieMstCtrl3::kRegister, r.epf5_strap4 = n711::RccDev0Epf5Strap4::kRegister;
  for (reg::Reg& e : r.s2a) e = N;
  r.gdc_sdma0 = N, r.gdc_ih = n711::Gdc0BifIhDoorbellRange::kRegister;
  r.gdc_vcn0 = n711::Gdc0BifVcn0DoorbellRange::kRegister, r.gdc_vcn1 = n711::Gdc0BifVcn1DoorbellRange::kRegister;
  r.gdc_csdma = n711::Gdc0BifCsdmaDoorbellRange::kRegister;
  r.gdc_vpe = n711::Gdc0BifVpeDoorbellRange::kRegister, r.gdc_vpe1 = n711::Gdc0BifVpe1DoorbellRange::kRegister;
  return r;
}

// NBIO 7.11.4 (NBIF 6.3.1 with NBIF 4.10 indices): only what Navi3x.md 15.1 and 1.1 give: the S2A entries at segment 3 and the revision
// strap. Every other register of the model is unknown here (status file, Open gaps).
constexpr NbioRegisters make_nbif631() {
  NbioRegisters r{};
  r.pcie_index = N, r.pcie_data = N, r.port_index = N, r.port_data = N;
  r.strap0 = reg::Reg{2, 0x21}, r.memsize = N, r.doorbell_aper_en = N;
  r.selfring_low = N, r.selfring_high = N, r.selfring_cntl = N, r.remap_mem_flush = N, r.remap_reg_flush = N;
  r.hdp_flush_req = N, r.hdp_flush_done = N, r.hdp_coherency_flush = N, r.interrupt_cntl = N, r.interrupt_cntl2 = N, r.fb_en = N;
  r.epf2_strap2 = N, r.mst_ctrl3 = N, r.epf5_strap4 = N;
  constexpr uint32_t kEntries[6] = {0x4F0AEB, 0x4F0AED, 0x4F0AEF, 0x4F0AF1, 0x4F0AF3, 0x4F0AF5};
  for (uint32_t e = 0; e < 6; ++e) r.s2a[e] = reg::Reg{3, kEntries[e]};
  r.gdc_sdma0 = N, r.gdc_ih = N, r.gdc_vcn0 = N, r.gdc_vcn1 = N, r.gdc_csdma = N, r.gdc_vpe = N, r.gdc_vpe1 = N;
  return r;
}

// NBIO 7.11.5: the revision strap only (1.1); its own header's indices are not in the document.
constexpr NbioRegisters make_nbio7115() {
  NbioRegisters r = make_nbif631();
  for (reg::Reg& e : r.s2a) e = N;
  return r;
}

constexpr NbioRegisters make_unknown() {
  NbioRegisters r = make_nbio7115();
  r.strap0 = N;
  return r;
}

constexpr NbioRegisters kNbio43Regs = make_nbio43();
constexpr NbioRegisters kNbio77Regs = make_nbio77();
constexpr NbioRegisters kNbio711Regs = make_nbio711();
constexpr NbioRegisters kNbif631Regs = make_nbif631();
constexpr NbioRegisters kNbio7115Regs = make_nbio7115();
constexpr NbioRegisters kUnknownRegs = make_unknown();

constexpr bool fits(RegisterField f, uint32_t value) { return f.bits >= 32 || value < (uint32_t{1} << f.bits); }
constexpr uint32_t mask(RegisterField f) { return static_cast<uint32_t>(f.mask()); }
constexpr uint32_t place(RegisterField f, uint32_t v) { return static_cast<uint32_t>(f.place(v)); }

// The GDC0 range fields (offset [11:2] on every GDC0 range; size [20:16], or [23:16] on the CSDMA range).
constexpr RegisterField kGdcOffset{2, 10}, kGdcSize{16, 5}, kGdcCsdmaSize{16, 8};

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// Without an index-high register the PCIe pair reaches 32-bit addresses only (AmdgpuCore.md 6.2).
constexpr uint32_t kIndirectWordLimit = 0x40000000u;

}  // namespace

const char* nbio_status_name(NbioStatus status) {
  switch (status) {
    case NbioStatus::kOk: return "ok";
    case NbioStatus::kAbsent: return "register absent";
    case NbioStatus::kBadValue: return "bad value";
    case NbioStatus::kNotApplicable: return "not applicable";
    case NbioStatus::kTimeout: return "timeout";
  }
  return "unknown";
}

const NbioRegisters& nbio_registers(NbioModel model) {
  switch (model) {
    case NbioModel::kNbio43: return kNbio43Regs;
    case NbioModel::kNbio77: return kNbio77Regs;
    case NbioModel::kNbio711: return kNbio711Regs;
    case NbioModel::kNbif631: return kNbif631Regs;
    case NbioModel::kNbio7115: return kNbio7115Regs;
    case NbioModel::kUnknown: break;
  }
  return kUnknownRegs;
}

bool hdp_flush_bit(HdpClient client, uint32_t pipe_or_instance, uint32_t* bit) {
  // CP0..CP9 are bits 0 to 9, SDMA0 / SDMA1 bits 10 / 11 (AmdgpuCore.md); gfx has 2 pipes, compute 4 (from CP2: CP2..CP5), SDMA 2 engines.
  uint32_t value = 0;
  switch (client) {
    case HdpClient::kGfx:
      if (pipe_or_instance >= 2) [[unlikely]] return false;
      value = 1u << pipe_or_instance;
      break;
    case HdpClient::kCompute:
      if (pipe_or_instance >= 4) [[unlikely]] return false;
      value = 1u << (2 + pipe_or_instance);
      break;
    case HdpClient::kSdma:
      if (pipe_or_instance >= 2) [[unlikely]] return false;
      value = 1u << (10 + pipe_or_instance);
      break;
  }
  *bit = value;
  return true;
}

AmdNavi3xNbio::AmdNavi3xNbio(amd_core::AmdCoreMmio& mmio, NbioModel model, ArrayView<const uint32_t> bases)
    : mmio_(mmio), model_(model), regs_(nbio_registers(model)), bases_(bases) {}

NbioStatus AmdNavi3xNbio::configure_indirect() {
  indirect_ready_ = false;
  if (!present(regs_.pcie_index) || !present(regs_.pcie_data)) [[unlikely]] return NbioStatus::kAbsent;
  uint32_t index = 0, data = 0;
  // The pair itself must be reachable directly (word() refuses indirect registers while the pair is not set).
  if (!word(regs_.pcie_index, &index) || !word(regs_.pcie_data, &data)) [[unlikely]] return NbioStatus::kAbsent;
  uint32_t port_index = 0, port_data = 0;
  const bool port = present(regs_.port_index) && present(regs_.port_data);
  if (port && (!word(regs_.port_index, &port_index) || !word(regs_.port_data, &port_data))) [[unlikely]] return NbioStatus::kAbsent;
  mmio_.set_pcie_pair(index, data, 0);
  if (port) mmio_.set_pcie_port_pair(port_index, port_data);
  indirect_ready_ = true;
  return NbioStatus::kOk;
}

bool AmdNavi3xNbio::word(reg::Reg r, uint32_t* out) const {
  if (!present(r) || r.segment >= bases_.size()) [[unlikely]] return false;
  const uint32_t base = bases_[r.segment];
  if (r.index > kAllOnes - base) [[unlikely]] return false;
  const uint32_t w = base + r.index;
  if (uint64_t{w} >= mmio_.words() && (!indirect_ready_ || w >= kIndirectWordLimit)) [[unlikely]] return false;
  *out = w;
  return true;
}

uint32_t AmdNavi3xNbio::read(reg::Reg r) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return kAllOnes;
  return mmio_.read(w);
}

NbioStatus AmdNavi3xNbio::write(reg::Reg r, uint32_t value) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return NbioStatus::kAbsent;
  mmio_.write(w, value);
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::update(reg::Reg r, uint32_t m, uint32_t value) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return NbioStatus::kAbsent;
  (void)mmio_.update(w, m, value);
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::port_read(reg::Reg r, uint32_t* value) {
  if (!present(r) || r.segment >= bases_.size() || !indirect_ready_ || !present(regs_.port_index)) [[unlikely]] return NbioStatus::kAbsent;
  const uint32_t base = bases_[r.segment];
  if (r.index > kAllOnes - base || base + r.index >= kIndirectWordLimit) [[unlikely]] return NbioStatus::kAbsent;
  if (!mmio_.pcie_port_read(base + r.index, value)) [[unlikely]] return NbioStatus::kAbsent;
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::port_write(reg::Reg r, uint32_t value) {
  if (!present(r) || r.segment >= bases_.size() || !indirect_ready_ || !present(regs_.port_index)) [[unlikely]] return NbioStatus::kAbsent;
  const uint32_t base = bases_[r.segment];
  if (r.index > kAllOnes - base || base + r.index >= kIndirectWordLimit) [[unlikely]] return NbioStatus::kAbsent;
  if (!mmio_.pcie_port_write(base + r.index, value)) [[unlikely]] return NbioStatus::kAbsent;
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::smn_read(uint32_t address, uint32_t* value) {
  if (!indirect_ready_) [[unlikely]] return NbioStatus::kAbsent;
  if ((address & 3) != 0) [[unlikely]] return NbioStatus::kBadValue;
  if (!mmio_.pcie_read(address, value)) [[unlikely]] return NbioStatus::kAbsent;
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::smn_write(uint32_t address, uint32_t value) {
  if (!indirect_ready_) [[unlikely]] return NbioStatus::kAbsent;
  if ((address & 3) != 0) [[unlikely]] return NbioStatus::kBadValue;
  if (!mmio_.pcie_write(address, value)) [[unlikely]] return NbioStatus::kAbsent;
  return NbioStatus::kOk;
}

namespace {
// The DIDT pair is a GC register pair (the same index under every GC header).
constexpr amd_core::IndexDataPair kDidtPair{reg::gc_dword(reg::gc::DidtIndIndex::kRegister), reg::gc_dword(reg::gc::DidtIndData::kRegister),
                                            0xFFFFFFFFu, false};
}  // namespace

uint32_t AmdNavi3xNbio::didt_read(uint32_t index) { return mmio_.indexed_read(kDidtPair, index); }
void AmdNavi3xNbio::didt_write(uint32_t index, uint32_t value) { mmio_.indexed_write(kDidtPair, index, value); }

NbioStatus AmdNavi3xNbio::read_strap0(Strap0* out) {
  uint32_t w = 0;
  if (!word(regs_.strap0, &w)) [[unlikely]] return NbioStatus::kAbsent;
  *out = decode_strap0(mmio_.read(w));
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::memsize_mib(uint32_t* out) {
  uint32_t w = 0;
  if (!word(regs_.memsize, &w)) [[unlikely]] return NbioStatus::kAbsent;
  const uint32_t value = mmio_.read(w);
  if (value == kAllOnes) return NbioStatus::kNotApplicable;   // in reset, or not back yet (15.1)
  *out = value;
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::set_clock_gating(const ChipInfo& chip, bool enable) {
  const bool mgcg = (chip.cg_flags & kCgBifMgcg) != 0, ls = (chip.cg_flags & kCgBifLs) != 0;
  if ((!mgcg && !ls) || model_ == NbioModel::kNbio7115) return NbioStatus::kNotApplicable;
  reg::Reg cpm = kNoRegister, cntl2 = kNoRegister;
  switch (model_) {
    case NbioModel::kNbio43: cpm = n43::CpmControl::kRegister, cntl2 = n43::PcieCntl2::kRegister; break;
    case NbioModel::kNbio77: cpm = n77::Bif0CpmControl::kRegister, cntl2 = n77::Bif0PcieCntl2::kRegister; break;
    case NbioModel::kNbio711:
      cpm = n711::BifBif256Ci256Rc3x4Usb4CpmControl::kRegister, cntl2 = n711::BifBif256Ci256Rc3x4Usb4PcieCntl2::kRegister;
      break;
    case NbioModel::kNbif631:
    case NbioModel::kNbio7115:
    case NbioModel::kUnknown: break;
  }
  // The same fields in every header that names them; the 7.11 registers take these positions too.
  using Cpm = n43::CpmControl;
  using Cntl2 = n43::PcieCntl2;
  static_assert(Cpm::kRefclkRegsGateEnable.shift == n77::Bif0CpmControl::kRefclkRegsGateEnable.shift &&
                Cntl2::kSlvMemLsEn.shift == n77::Bif0PcieCntl2::kSlvMemLsEn.shift);
  uint32_t cpm_word = 0, cntl2_word = 0;
  if ((mgcg && !word(cpm, &cpm_word)) || (ls && !word(cntl2, &cntl2_word))) [[unlikely]] return NbioStatus::kAbsent;
  if (mgcg) {
    const uint32_t gates = mask(Cpm::kLclkDynGateEnable) | mask(Cpm::kTxclkDynGateEnable) | mask(Cpm::kTxclkLcntGateEnable) |
                           mask(Cpm::kTxclkRegsGateEnable) | mask(Cpm::kTxclkPrbsGateEnable) | mask(Cpm::kRefclkRegsGateEnable);
    (void)mmio_.update(cpm_word, gates, enable ? gates : 0u);
  }
  if (ls) (void)mmio_.update(cntl2_word, mask(Cntl2::kSlvMemLsEn), enable ? mask(Cntl2::kSlvMemLsEn) : 0u);
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::program_aspm(const CommonInitConfig& config) {
  if (model_ != NbioModel::kNbio43 || !config.discrete || !config.aspm) return NbioStatus::kNotApplicable;
  const uint32_t pcie = config.pcie.base();
  if (pcie != ip_version(7, 4, 0) && pcie != ip_version(7, 6, 0)) return NbioStatus::kNotApplicable;

  using LcCntl = n43::PcieLcCntl;
  using LcCntl3 = n43::PcieLcCntl3;
  using Strap3 = n43::RccStrap0RccBifStrap3;
  using Strap5 = n43::RccStrap0RccBifStrap5;
  using DevCntl2 = n43::BifCfgDev0Epf0DeviceCntl2;
  using LcCntl2 = n43::Pswusp0PcieLcCntl2;
  // Every register of the sequence first.
  uint32_t lc = 0, lc7 = 0, lc3 = 0, strap3 = 0, strap5 = 0, devcntl2 = 0, ltr_cap = 0, lc2 = 0, lc4 = 0, rx = 0, ltr = 0, strap2 = 0;
  if (!word(LcCntl::kRegister, &lc) || !word(n43::PcieLcCntl7::kRegister, &lc7) || !word(LcCntl3::kRegister, &lc3) ||
      !word(Strap3::kRegister, &strap3) || !word(Strap5::kRegister, &strap5) || !word(DevCntl2::kRegister, &devcntl2) ||
      !word(n43::BifCfgDev0Epf0PcieLtrCap::kRegister, &ltr_cap) || !word(LcCntl2::kRegister, &lc2) ||
      !word(n43::PcieLcCntl4::kRegister, &lc4) || !word(n43::PcieLcRxrecoverRxstandbyCntl::kRegister, &rx) ||
      !word(n43::RccEpDev00EpPcieTxLtrCntl::kRegister, &ltr) || !word(n43::RccStrap0RccBifStrap2::kRegister, &strap2)) [[unlikely]] {
    return NbioStatus::kAbsent;
  }
  // 1.
  (void)mmio_.update(lc, mask(LcCntl::kLcL1Inactivity) | mask(LcCntl::kLcL0sInactivity) | mask(LcCntl::kLcPmiToL1Dis),
                     place(LcCntl::kLcPmiToL1Dis, 1));
  // 2.
  (void)mmio_.update(lc7, mask(n43::PcieLcCntl7::kLcNbifAspmInputEn), place(n43::PcieLcCntl7::kLcNbifAspmInputEn, 1));
  (void)mmio_.update(lc3, mask(LcCntl3::kLcDscDontEnterL23AfterPmeAck), place(LcCntl3::kLcDscDontEnterL23AfterPmeAck, 1));
  // 3.
  (void)mmio_.update(strap3, mask(Strap3::kStrapVlinkAspmIdleTimer) | mask(Strap3::kStrapVlinkPmL1EntryTimer), 0);
  (void)mmio_.update(strap5, mask(Strap5::kStrapVlinkLdnEntryTimer), 0);
  // 4.
  (void)mmio_.update(devcntl2, mask(DevCntl2::kLtrEn), 0);
  mmio_.write(ltr_cap, 0x10011001);
  // 5.
  (void)mmio_.update(lc2, mask(LcCntl2::kLcAllowPdwnInL1) | mask(LcCntl2::kLcAllowPdwnInL23) | mask(LcCntl2::kLcRcvL0ToRcvL0sDis),
                     place(LcCntl2::kLcAllowPdwnInL1, 1) | place(LcCntl2::kLcAllowPdwnInL23, 1));
  // 6.
  (void)mmio_.update(lc4, mask(n43::PcieLcCntl4::kLcL1Powerdown), place(n43::PcieLcCntl4::kLcL1Powerdown, 1));
  (void)mmio_.update(rx, mask(n43::PcieLcRxrecoverRxstandbyCntl::kLcRxL0sStandbyEn), place(n43::PcieLcRxrecoverRxstandbyCntl::kLcRxL0sStandbyEn, 1));
  // 7. LTR, when the bridge has it (7.2 step 1): 0x35EB has LTR_PRIV_MSG_DIS_IN_PM_NON_D0 [14] and LTR_PRIV_RST_LTR_IN_DL_DOWN [15] clear.
  if (config.bridge_ltr) {
    static_assert((0x35EBu & (1u << 14 | 1u << 15)) == 0);
    mmio_.write(ltr, 0x35EB);
    (void)mmio_.update(strap2, mask(n43::RccStrap0RccBifStrap2::kStrapLtrInAspml1Dis), 0);
    (void)mmio_.update(devcntl2, mask(DevCntl2::kLtrEn), place(DevCntl2::kLtrEn, 1));
  }
  // 8.
  mmio_.write(strap3, mmio_.read(strap3) | place(Strap3::kStrapVlinkAspmIdleTimer, 0x5DE0) | place(Strap3::kStrapVlinkPmL1EntryTimer, 0x10));
  mmio_.write(strap5, mmio_.read(strap5) | place(Strap5::kStrapVlinkLdnEntryTimer, 0x10));
  // 9.
  (void)mmio_.update(lc, mask(LcCntl::kLcL0sInactivity) | mask(LcCntl::kLcL1Inactivity) | mask(LcCntl::kLcPmiToL1Dis),
                     place(LcCntl::kLcL1Inactivity, 9));
  // 10.
  (void)mmio_.update(lc3, mask(LcCntl3::kLcDscDontEnterL23AfterPmeAck), 0);
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::register_init(IpVersion nbio) {
  switch (model_) {
    case NbioModel::kNbio43:
    case NbioModel::kNbif631:
    case NbioModel::kNbio7115: {
      // Clear STRAP_NO_SOFT_RESET_DEV0_F2 and nothing else. (7.11.4 / 7.11.5: the register's index is not given: kAbsent.)
      uint32_t w = 0;
      if (!word(regs_.epf2_strap2, &w)) [[unlikely]] return NbioStatus::kAbsent;
      (void)mmio_.update(w, mask(n43::RccDev0Epf2Strap2::kStrapNoSoftResetDev0F2), 0);
      return NbioStatus::kOk;
    }
    case NbioModel::kNbio77:
    case NbioModel::kNbio711: {
      uint32_t mst = 0, strap4 = 0;
      // Bit 23 of RCC_DEV0_EPF5_STRAP4 is cleared on 7.7.0 and 7.11.0 to 7.11.3, not on 7.7.1.
      const bool clear_strap4 = !(model_ == NbioModel::kNbio77 && nbio.revision != 0);
      if (!word(regs_.mst_ctrl3, &mst) || (clear_strap4 && !word(regs_.epf5_strap4, &strap4))) [[unlikely]] return NbioStatus::kAbsent;
      using M = n77::Bif0PcieMstCtrl3;   // (the 7.11 register has the same two fields at the same places)
      static_assert(M::kCiSwusMaxReadRequestSizeMode.shift == n711::BifBif256Ci256Rc3x4Usb4PcieMstCtrl3::kCiSwusMaxReadRequestSizeMode.shift);
      static_assert(M::kCiSwusMaxReadRequestSizePriv.shift == n711::BifBif256Ci256Rc3x4Usb4PcieMstCtrl3::kCiSwusMaxReadRequestSizePriv.shift);
      (void)mmio_.update(mst, mask(M::kCiSwusMaxReadRequestSizeMode) | mask(M::kCiSwusMaxReadRequestSizePriv),
                         place(M::kCiSwusMaxReadRequestSizeMode, 1) | place(M::kCiSwusMaxReadRequestSizePriv, 1));
      if (clear_strap4) (void)mmio_.update(strap4, 1u << 23, 0);
      return NbioStatus::kOk;
    }
    case NbioModel::kUnknown: break;
  }
  return NbioStatus::kAbsent;
}

NbioStatus AmdNavi3xNbio::remap_hdp(uint32_t hole_byte) {
  uint32_t mem = 0, regw = 0;
  if (!word(regs_.remap_mem_flush, &mem) || !word(regs_.remap_reg_flush, &regw)) [[unlikely]] return NbioStatus::kAbsent;
  // ADDRESS [18:2] holds the byte address bits 18:2: the hole must be dword aligned, and hole + 4 must fit too.
  constexpr RegisterField kAddress = n43::BifBx0RemapHdpMemFlushCntl::kAddress;
  if ((hole_byte & 3) != 0 || hole_byte > kAllOnes - 4 || !fits(kAddress, (hole_byte + 4) >> 2)) [[unlikely]] return NbioStatus::kBadValue;
  mmio_.write(mem, place(kAddress, hole_byte >> 2));
  mmio_.write(regw, place(kAddress, (hole_byte + 4) >> 2));
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::enable_doorbell_aperture(bool enable) {
  uint32_t w = 0;
  if (!word(regs_.doorbell_aper_en, &w)) [[unlikely]] return NbioStatus::kAbsent;
  (void)mmio_.update(w, 1u, enable ? 1u : 0u);   // BIF_DOORBELL_APER_EN [0] on every model
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::set_selfring_aperture(bool enable, uint64_t doorbell_bus_address) {
  uint32_t low = 0, high = 0, cntl = 0;
  if (!word(regs_.selfring_low, &low) || !word(regs_.selfring_high, &high) || !word(regs_.selfring_cntl, &cntl)) [[unlikely]] {
    return NbioStatus::kAbsent;
  }
  if (!enable) {
    mmio_.write(cntl, 0);
    return NbioStatus::kOk;
  }
  using C = n43::BifBxPf0DoorbellSelfringGpaAperCntl;
  mmio_.write(low, static_cast<uint32_t>(doorbell_bus_address));
  mmio_.write(high, static_cast<uint32_t>(doorbell_bus_address >> 32));
  mmio_.write(cntl, place(C::kDoorbellSelfringGpaAperEn, 1) | place(C::kDoorbellSelfringGpaAperMode, 1) |
                        place(C::kDoorbellSelfringGpaAperSize, 0));
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::restore_fb_enable() {
  uint32_t w = 0;
  if (!word(regs_.fb_en, &w)) [[unlikely]] return NbioStatus::kAbsent;
  (void)mmio_.update(w, 3u, 3u);   // FB_READ_EN [0], FB_WRITE_EN [1]
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::common_init(const CommonInitConfig& config, HdpFlushPolicy* policy) {
  const bool remap = !config.sriov && config.cpu_page_bytes == 4096;
  // Resolve what steps 2 to 4 write before step 1 writes anything.
  uint32_t scratch = 0;
  bool step2 = false;
  if (model_ == NbioModel::kNbio77 || model_ == NbioModel::kNbio711) {
    const bool clear_strap4 = !(model_ == NbioModel::kNbio77 && config.nbio.revision != 0);
    step2 = word(regs_.mst_ctrl3, &scratch) && (!clear_strap4 || word(regs_.epf5_strap4, &scratch));
  } else {
    step2 = word(regs_.epf2_strap2, &scratch);
  }
  if (!step2 || (remap && (!word(regs_.remap_mem_flush, &scratch) || !word(regs_.remap_reg_flush, &scratch))) ||
      !word(regs_.doorbell_aper_en, &scratch)) [[unlikely]] {
    return NbioStatus::kAbsent;
  }
  if (config.discrete && config.aspm) {
    const NbioStatus aspm = program_aspm(config);
    if (aspm != NbioStatus::kOk && aspm != NbioStatus::kNotApplicable) [[unlikely]] return aspm;
  }
  NbioStatus status = register_init(config.nbio);
  if (status != NbioStatus::kOk) [[unlikely]] return status;
  if (remap) {
    status = remap_hdp(kHdpRemapByte);
    if (status != NbioStatus::kOk) [[unlikely]] return status;
  }
  status = enable_doorbell_aperture(true);
  if (status != NbioStatus::kOk) [[unlikely]] return status;
  if (policy) policy->remapped = remap;
  return NbioStatus::kOk;
}

Optional<bool> AmdNavi3xNbio::needs_reset_before_init(amd_core::AmdCoreMmio& mmio, uint32_t mp0_segment0_base, bool s3_resume,
                                                      driver::ITimeSource& time) {
  if (mp0_segment0_base > kAllOnes - kMp0C2pmsg81) [[unlikely]] return Optional<bool>();
  const uint32_t w = mp0_segment0_base + kMp0C2pmsg81;
  const uint32_t first = mmio.read(w);
  if (!s3_resume) return Optional<bool>(first != 0);
  time.delay_us(100'000);
  return Optional<bool>(mmio.read(w) != first);
}

NbioStatus AmdNavi3xNbio::s2a_write(uint32_t entry, uint32_t value, bool enable) {
  uint32_t w = 0;
  if (entry >= 6 || !word(regs_.s2a[entry], &w)) [[unlikely]] return NbioStatus::kAbsent;
  const uint32_t fields = mask(s2a::kEnable) | mask(s2a::kAwid) | mask(s2a::kRangeOffset) | mask(s2a::kRangeSize) | mask(s2a::kAwaddr3128);
  if (!enable) {
    (void)mmio_.update(w, mask(s2a::kEnable) | mask(s2a::kRangeSize), 0);
    return NbioStatus::kOk;
  }
  (void)mmio_.update(w, fields, value);
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::gdc_range(reg::Reg r, RegisterField offset, RegisterField size, uint32_t slot, uint32_t slots) {
  if (!present(r)) [[unlikely]] return NbioStatus::kAbsent;
  if (slots != 0 && (!fits(offset, slot) || !fits(size, slots))) [[unlikely]] return NbioStatus::kBadValue;
  uint32_t value = 0;
  NbioStatus status = port_read(r, &value);
  if (status != NbioStatus::kOk) [[unlikely]] return status;
  value = slots == 0 ? value & ~mask(size) : (value & ~(mask(offset) | mask(size))) | place(offset, slot) | place(size, slots);
  return port_write(r, value);
}

NbioStatus AmdNavi3xNbio::route_cp() {
  if (model_ == NbioModel::kNbio77 || model_ == NbioModel::kNbio711) return NbioStatus::kNotApplicable;   // no CP range register
  uint32_t e0 = 0, e3 = 0;
  if (!uses_s2a_routing(model_) || !word(regs_.s2a[0], &e0) || !word(regs_.s2a[3], &e3)) [[unlikely]] return NbioStatus::kAbsent;
  mmio_.write(e0, s2a::kCpEntry0);
  mmio_.write(e3, s2a::kCpEntry3);
  return NbioStatus::kOk;
}

NbioStatus AmdNavi3xNbio::route_sdma(uint32_t first_slot, uint32_t instances) {
  if (instances > 2) [[unlikely]] return NbioStatus::kBadValue;
  const uint32_t size = doorbell::kSdmaSlotsPerEngine * instances;
  if (uses_s2a_routing(model_)) {
    if (instances != 0 && (!fits(s2a::kRangeOffset, first_slot) || !fits(s2a::kRangeSize, size))) [[unlikely]] return NbioStatus::kBadValue;
    return s2a_write(2, s2a::entry(0xE, first_slot, size, 3), instances != 0);
  }
  if (model_ == NbioModel::kNbio77 || model_ == NbioModel::kNbio711) return gdc_range(regs_.gdc_csdma, kGdcOffset, kGdcCsdmaSize, first_slot, size);
  return NbioStatus::kAbsent;
}

NbioStatus AmdNavi3xNbio::route_ih(uint32_t slot, bool enable) {
  const uint32_t size = ih_doorbell_range_size(model_);
  if (uses_s2a_routing(model_)) {
    if (enable && !fits(s2a::kRangeOffset, slot)) [[unlikely]] return NbioStatus::kBadValue;
    return s2a_write(1, s2a::entry(0, slot, size, 0), enable);
  }
  if (model_ == NbioModel::kNbio77 || model_ == NbioModel::kNbio711) return gdc_range(regs_.gdc_ih, kGdcOffset, kGdcSize, slot, enable ? size : 0);
  return NbioStatus::kAbsent;
}

NbioStatus AmdNavi3xNbio::route_vcn(uint32_t instance, uint32_t slot, bool enable) {
  if (instance > 1) [[unlikely]] return NbioStatus::kBadValue;
  constexpr uint32_t kVcnSize = 8;
  if (model_ == NbioModel::kNbio43 || (model_ == NbioModel::kNbif631 && instance == 0)) {
    // Entry 4: AWID 4, nibble 4; entry 5: AWID 7, nibble 7.
    if (enable && !fits(s2a::kRangeOffset, slot)) [[unlikely]] return NbioStatus::kBadValue;
    const uint32_t id = instance == 0 ? 4 : 7;
    return s2a_write(4 + instance, s2a::entry(id, slot, kVcnSize, id), enable);
  }
  if (model_ == NbioModel::kNbio77 || model_ == NbioModel::kNbio711) {
    return gdc_range(instance == 0 ? regs_.gdc_vcn0 : regs_.gdc_vcn1, kGdcOffset, kGdcSize, slot, enable ? kVcnSize : 0);
  }
  return NbioStatus::kAbsent;   // 7.11.4 has no second VCN entry; 7.11.5 lists none
}

NbioStatus AmdNavi3xNbio::route_vpe(uint32_t slot, uint32_t slots, bool enable) {
  if (model_ == NbioModel::kNbio7115) {
    if (enable && (!fits(s2a::kRangeOffset, slot) || !fits(s2a::kRangeSize, slots))) [[unlikely]] return NbioStatus::kBadValue;
    return s2a_write(5, s2a::entry(0xF, slot, slots, 0xF), enable && slots != 0);
  }
  if (model_ == NbioModel::kNbio711) return gdc_range(regs_.gdc_vpe, kGdcOffset, kGdcSize, slot, enable ? slots : 0);
  return NbioStatus::kAbsent;   // 7.7 and 4.3 have no VPE; 7.11.4's entry 5 is named without its AWID (Open gaps)
}

HdpResult AmdNavi3xNbio::hdp_flush(const HdpFlushPolicy& policy) {
  if (policy.skip) return HdpResult::kNotNeeded;
  uint32_t memsize = 0;
  const bool readback = word(regs_.memsize, &memsize);
  if (policy.remapped) {
    if (uint64_t{kHdpRemapByte} + 4 > mmio_.space().length()) [[unlikely]] return HdpResult::kFailed;
    mmio_.space().write32(kHdpRemapByte, 0);
  } else {
    uint32_t w = 0;
    if (!word(regs_.hdp_coherency_flush, &w)) [[unlikely]] return HdpResult::kFailed;
    mmio_.write(w, 0);
  }
  if (readback) (void)mmio_.read(memsize);   // the read makes the posted write land
  return HdpResult::kFlushed;
}

bool AmdNavi3xNbio::emit_hdp_flush(amd_core::AmdCorePm4Writer& writer, HdpClient client, uint32_t pipe) {
  uint32_t req = 0, done = 0, bit = 0;
  if (client == HdpClient::kSdma || !hdp_flush_bit(client, pipe, &bit) || !word(regs_.hdp_flush_req, &req) ||
      !word(regs_.hdp_flush_done, &done)) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.write_then_wait(req, done, bit, bit, 0x20);
  return writer.ok();
}

bool AmdNavi3xNbio::emit_hdp_flush(amd_core::AmdCoreSdmaWriter& writer, uint32_t instance) {
  uint32_t req = 0, done = 0, bit = 0;
  if (!hdp_flush_bit(HdpClient::kSdma, instance, &bit) || !word(regs_.hdp_flush_req, &req) || !word(regs_.hdp_flush_done, &done)) [[unlikely]] {
    writer.refuse();
    return false;
  }
  writer.hdp_flush(done, req, bit);
  return writer.ok();
}

bool kernel_ring_config(KernelRing ring, uint32_t n, amd_core::RingConfig* out) {
  amd_core::RingConfig c;
  uint32_t index = 0;
  switch (ring) {
    case KernelRing::kGfx:
      if (n >= 2) [[unlikely]] return false;
      c.type = amd_core::RingType::kGfx, index = doorbell::kGfxRing0 + n;
      break;
    case KernelRing::kCompute:
      if (n >= doorbell::kComputeRings) [[unlikely]] return false;
      c.type = amd_core::RingType::kCompute, index = doorbell::kComputeRing0 + n;
      break;
    case KernelRing::kMesScheduler:
      if (n != 0) [[unlikely]] return false;
      c.type = amd_core::RingType::kMes, index = doorbell::kMesScheduler;
      break;
    case KernelRing::kMesKiq:
      if (n != 0) [[unlikely]] return false;
      c.type = amd_core::RingType::kKiq, index = doorbell::kMesKiq;
      break;
    case KernelRing::kSdma:
      if (n >= 2) [[unlikely]] return false;
      c.type = amd_core::RingType::kSdma, index = doorbell::sdma_engine(n);
      break;
  }
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = doorbell::slot(index);
  c.doorbell_64 = true;
  *out = c;
  return true;
}

amd_core::IhDoorbells ih_doorbell_slots() {
  amd_core::IhDoorbells d;
  d.ring0 = doorbell::slot(doorbell::kIhRing0);
  d.ring1 = doorbell::slot(doorbell::kIhRing1);
  d.retry_cam = doorbell::slot(doorbell::kIhRetryCam);
  return d;
}

}  // namespace hardware::amd_navi3x
