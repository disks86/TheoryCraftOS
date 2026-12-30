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

// Host test of the NBIO side of GC 11 (Navi3x.md 4, 6, 7.2, 15.1, 15.5) against FakeAmdNavi3xNbio: the indirect pairs per NBIO model,
// DIDT and SMN access, the common init with the NBIO 4.3 ASPM sequence, the per-model strap writes, the doorbell routing of every client
// (S2A entries and GDC0 ranges through the PCIe-port pair), the HDP flush from the CPU and on gfx / compute / SDMA rings, the VRAM size
// register, the reset-before-init check, and the doorbells of the kernel rings committed through AmdCoreRing.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
namespace n43 = hardware::amd_navi3x::reg::nbio_4_3_0;
namespace n77 = hardware::amd_navi3x::reg::nbio_7_7_0;
namespace n711 = hardware::amd_navi3x::reg::nbio_7_11_0;
namespace amd_core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ArrayView<const uint32_t> bases() { return ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6); }

struct Rig {
  explicit Rig(NbioModel model) : fake(model), mmio(fake.bar, time), nbio(mmio, model, bases()) {}
  FakeAmdNavi3xNbio fake;
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio;
  AmdNavi3xNbio nbio;
};

void test_register_sets() {
  const NbioRegisters& r43 = nbio_registers(NbioModel::kNbio43);
  CHECK(r43.pcie_index == n43::BifBxPf0RsmuIndex::kRegister && !present(r43.port_index) && present(r43.doorbell_aper_en));
  CHECK(r43.s2a[0] == n43::S2aDoorbellEntry0Ctrl::kRegister && r43.s2a[5] == n43::S2aDoorbellEntry5Ctrl::kRegister && !present(r43.gdc_ih));
  const NbioRegisters& r77 = nbio_registers(NbioModel::kNbio77);
  CHECK(r77.pcie_index == n77::BifBx0PcieIndex2::kRegister && r77.port_index == n77::BifBxPf0RsmuIndex::kRegister);
  CHECK(!present(r77.s2a[0]) && present(r77.gdc_csdma) && !present(r77.gdc_vcn1) && !present(r77.gdc_vpe));
  const NbioRegisters& r711 = nbio_registers(NbioModel::kNbio711);
  CHECK(r711.pcie_index == n711::BifBx1PcieIndex2::kRegister && r711.port_index == n711::BifBxPf1RsmuIndex::kRegister);
  CHECK(r711.remap_mem_flush == n711::BifBx0RemapHdpMemFlushCntl::kRegister && present(r711.gdc_vpe) && present(r711.gdc_vcn1));
  CHECK(r711.strap0 == n711::RccStrap1RccDev0Epf0Strap0::kRegister);
  // 7.11.4: only the S2A entries (segment 3) and the strap of the document.
  const NbioRegisters& r1114 = nbio_registers(NbioModel::kNbif631);
  CHECK((r1114.s2a[0] == hardware::amd_navi3x::reg::Reg{3, 0x4F0AEB}) && (r1114.s2a[5] == hardware::amd_navi3x::reg::Reg{3, 0x4F0AF5}));
  CHECK(!present(r1114.pcie_index) && !present(r1114.doorbell_aper_en) && (r1114.strap0 == hardware::amd_navi3x::reg::Reg{2, 0x21}));
  const NbioRegisters& r1115 = nbio_registers(NbioModel::kNbio7115);
  CHECK(!present(r1115.s2a[0]) && present(r1115.strap0));
  CHECK(!present(nbio_registers(NbioModel::kUnknown).strap0));
  CHECK(nbio_status_name(NbioStatus::kAbsent)[0] != 0);
}

void test_indirect() {
  Rig rig(NbioModel::kNbio43);
  // Before the pair is named, a register beyond the BAR is refused and nothing is written.
  uint32_t w = 0;
  CHECK(!rig.nbio.word(n43::S2aDoorbellEntry0Ctrl::kRegister, &w));
  CHECK(rig.nbio.write(n43::S2aDoorbellEntry0Ctrl::kRegister, 1) == NbioStatus::kAbsent && rig.fake.total_writes() == 0);
  CHECK(rig.nbio.read(n43::S2aDoorbellEntry0Ctrl::kRegister) == 0xFFFFFFFF);
  // A direct register works without it.
  rig.fake.set(n43::RccStrap0RccDev0Epf0Strap0::kRegister, 0x0C1A744C);
  Strap0 strap{};
  CHECK(rig.nbio.read_strap0(&strap) == NbioStatus::kOk && strap.device_id == 0x744C && strap.major == 0xA && strap.minor == 1 &&
        strap.silicon_revision == 0xC);
  CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk && rig.nbio.indirect_ready());
  CHECK(rig.nbio.write(n43::S2aDoorbellEntry0Ctrl::kRegister, 0x1234) == NbioStatus::kOk);
  CHECK(rig.fake.value(n43::S2aDoorbellEntry0Ctrl::kRegister) == 0x1234);
  CHECK(rig.fake.indirect_writes().size() == 1 && rig.fake.indirect_writes()[0].first == FakeAmdNavi3xNbio::byte(n43::S2aDoorbellEntry0Ctrl::kRegister));
  CHECK(rig.nbio.update(n43::S2aDoorbellEntry0Ctrl::kRegister, 0xF0, 0x50) == NbioStatus::kOk &&
        rig.fake.value(n43::S2aDoorbellEntry0Ctrl::kRegister) == 0x1254);
  // No port pair on NBIO 4.3.
  uint32_t v = 0;
  CHECK(rig.nbio.port_read(n77::Gdc0BifIhDoorbellRange::kRegister, &v) == NbioStatus::kAbsent);
  // SMN through the PCIe pair; misaligned refused.
  rig.fake.indirect[0x03B10A08] = 0xCAFE;
  CHECK(rig.nbio.smn_read(0x03B10A08, &v) == NbioStatus::kOk && v == 0xCAFE);
  CHECK(rig.nbio.smn_write(0x03B10A0C, 7) == NbioStatus::kOk && rig.fake.indirect[0x03B10A0C] == 7);
  CHECK(rig.nbio.smn_read(0x03B10A0A, &v) == NbioStatus::kBadValue);
  // DIDT: index then data, on the GC pair.
  const uint64_t didt_index = uint64_t{hardware::amd_navi3x::reg::gc_dword(hardware::amd_navi3x::reg::gc::DidtIndIndex::kRegister)} * 4;
  const uint64_t didt_data = uint64_t{hardware::amd_navi3x::reg::gc_dword(hardware::amd_navi3x::reg::gc::DidtIndData::kRegister)} * 4;
  CHECK(didt_index == 0x2E430 && didt_data == 0x2E434);
  rig.nbio.didt_write(0x40, 0x55);
  CHECK(rig.fake.bar.peek(didt_index) == 0x40 && rig.fake.bar.peek(didt_data) == 0x55);
  rig.fake.bar.poke(didt_data, 0x66);
  CHECK(rig.nbio.didt_read(0x41) == 0x66 && rig.fake.bar.peek(didt_index) == 0x41);

  // 7.11.4: the pair is not indexed, so it is never configured and the S2A entries are out of reach.
  Rig nbif(NbioModel::kNbif631);
  CHECK(nbif.nbio.configure_indirect() == NbioStatus::kAbsent && !nbif.nbio.indirect_ready());
  CHECK(nbif.nbio.route_cp() == NbioStatus::kAbsent && nbif.fake.total_writes() == 0);
  CHECK(nbif.nbio.smn_read(0x100, &v) == NbioStatus::kAbsent);
  // A segment base that overflows does not resolve.
  static constexpr uint32_t kBadBases[3] = {0, 0, 0xFFFFFFF0};
  FakeAmdNavi3xNbio fake(NbioModel::kNbio43);
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio(fake.bar, time);
  AmdNavi3xNbio bad(mmio, NbioModel::kNbio43, ArrayView<const uint32_t>(kBadBases, 3));
  CHECK(!bad.word(n43::RccDev0Epf0RccConfigMemsize::kRegister, &w));
  CHECK(!bad.word(n43::PcieLcCntl::kRegister, &w));   // segment 5: no base at all
}

// Every value the 15.5 sequence leaves, and the order in which PCIE_LC_CNTL and PCIE_LC_CNTL3 were written.
void test_common_init_nbio43() {
  Rig rig(NbioModel::kNbio43);
  CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
  using LcCntl = n43::PcieLcCntl;
  rig.fake.set(LcCntl::kRegister, LcCntl::kLcL1Inactivity.place(6) | LcCntl::kLcL0sInactivity.place(3) | 0x1);
  rig.fake.set(n43::RccStrap0RccBifStrap3::kRegister, 0x12345678);
  rig.fake.set(n43::RccStrap0RccBifStrap5::kRegister, 0xABCD1234);
  rig.fake.set(n43::RccDev0Epf2Strap2::kRegister, 0xFFFFFFFF);
  rig.fake.set(n43::RccStrap0RccBifStrap2::kRegister, 1u << 14);
  rig.fake.set(n43::Pswusp0PcieLcCntl2::kRegister, 1u << 21);
  CommonInitConfig config;
  config.nbio = {4, 3, 0};
  config.discrete = true;
  config.aspm = true;
  config.pcie = {7, 4, 0};
  config.bridge_ltr = true;
  HdpFlushPolicy policy;
  CHECK(rig.nbio.common_init(config, &policy) == NbioStatus::kOk && policy.remapped && !policy.skip);
  const uint32_t lc = rig.fake.value(LcCntl::kRegister);
  CHECK(LcCntl::kLcL1Inactivity.take(lc) == 9 && LcCntl::kLcL0sInactivity.take(lc) == 0 && LcCntl::kLcPmiToL1Dis.take(lc) == 0 && (lc & 1));
  const std::vector<std::pair<uint64_t, uint32_t>> log = rig.fake.indirect_writes();
  std::vector<uint32_t> lc_writes, lc3_writes;
  for (const auto& [at, value] : log) {
    if (at == FakeAmdNavi3xNbio::byte(LcCntl::kRegister)) lc_writes.push_back(value);
    if (at == FakeAmdNavi3xNbio::byte(n43::PcieLcCntl3::kRegister)) lc3_writes.push_back(value);
  }
  CHECK(lc_writes.size() == 2 && lc_writes[0] == (LcCntl::kLcPmiToL1Dis.place(1) | 1));   // step 1: inactivity cleared, PMI_TO_L1_DIS set
  CHECK(lc3_writes.size() == 2 && lc3_writes[0] == (1u << 23) && lc3_writes[1] == 0);    // steps 2 and 10
  CHECK(rig.fake.value(n43::PcieLcCntl7::kRegister) == (1u << 4));
  CHECK(rig.fake.value(n43::RccStrap0RccBifStrap3::kRegister) == (0x5DE0u | 0x10u << 16));
  CHECK(rig.fake.value(n43::RccStrap0RccBifStrap5::kRegister) == (0xABCD0000u | 0x10u));
  CHECK(rig.fake.value(n43::BifCfgDev0Epf0PcieLtrCap::kRegister) == 0x10011001);
  CHECK(rig.fake.value(n43::Pswusp0PcieLcCntl2::kRegister) == (1u << 17 | 1u << 18));
  CHECK(rig.fake.value(n43::PcieLcCntl4::kRegister) == (1u << 4) && rig.fake.value(n43::PcieLcRxrecoverRxstandbyCntl::kRegister) == (1u << 16));
  CHECK(rig.fake.value(n43::RccEpDev00EpPcieTxLtrCntl::kRegister) == 0x35EB && rig.fake.value(n43::RccStrap0RccBifStrap2::kRegister) == 0);
  CHECK(n43::BifCfgDev0Epf0DeviceCntl2::kLtrEn.take(rig.fake.value(n43::BifCfgDev0Epf0DeviceCntl2::kRegister)) == 1);
  // Step 2, 3, 4.
  CHECK(rig.fake.value(n43::RccDev0Epf2Strap2::kRegister) == ~(1u << 7));
  CHECK(rig.fake.value(n43::BifBx0RemapHdpMemFlushCntl::kRegister) == 0x7F000 && rig.fake.value(n43::BifBx0RemapHdpRegFlushCntl::kRegister) == 0x7F004);
  CHECK(rig.fake.value(n43::RccDev0Epf0RccDoorbellAperEn::kRegister) == 1);

  // Without LTR at the bridge: no LTR writes and LTR_EN stays cleared.
  Rig no_ltr(NbioModel::kNbio43);
  CHECK(no_ltr.nbio.configure_indirect() == NbioStatus::kOk);
  no_ltr.fake.set(n43::BifCfgDev0Epf0DeviceCntl2::kRegister, 1u << 10);
  config.bridge_ltr = false;
  CHECK(no_ltr.nbio.common_init(config) == NbioStatus::kOk);
  CHECK(no_ltr.fake.value(n43::BifCfgDev0Epf0DeviceCntl2::kRegister) == 0 && no_ltr.fake.value(n43::RccEpDev00EpPcieTxLtrCntl::kRegister) == 0);
  // PCIe IP 7.5.0, or ASPM off: the link registers are left alone.
  Rig other(NbioModel::kNbio43);
  CHECK(other.nbio.configure_indirect() == NbioStatus::kOk);
  config.pcie = {7, 5, 0};
  CHECK(other.nbio.program_aspm(config) == NbioStatus::kNotApplicable);
  CHECK(other.nbio.common_init(config) == NbioStatus::kOk && other.fake.value(n43::PcieLcCntl7::kRegister) == 0);
  config.pcie = {7, 6, 0};
  config.aspm = false;
  CHECK(other.nbio.program_aspm(config) == NbioStatus::kNotApplicable);
  // A virtual function: no remap, and the policy says so.
  Rig vf(NbioModel::kNbio43);
  CHECK(vf.nbio.configure_indirect() == NbioStatus::kOk);
  config.sriov = true;
  CHECK(vf.nbio.common_init(config, &policy) == NbioStatus::kOk && !policy.remapped);
  CHECK(vf.fake.value(n43::BifBx0RemapHdpMemFlushCntl::kRegister) == 0 && vf.fake.value(n43::RccDev0Epf0RccDoorbellAperEn::kRegister) == 1);
  // Without the indirect pair the step-2 strap of 4.3 is direct and works, but ASPM (indirect) is refused before anything is written.
  Rig cold(NbioModel::kNbio43);
  config.sriov = false;
  config.aspm = true;
  CHECK(cold.nbio.common_init(config) == NbioStatus::kAbsent && cold.fake.total_writes() == 0);
}

void test_common_init_apus() {
  CommonInitConfig config;
  config.discrete = false;
  config.aspm = true;   // ignored: not a discrete part
  for (const uint8_t rev : {uint8_t{0}, uint8_t{1}}) {
    Rig rig(NbioModel::kNbio77);
    CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
    rig.fake.set(n77::RccDev0Epf5Strap4::kRegister, 0xFFFFFFFF);
    config.nbio = {7, 7, rev};
    CHECK(rig.nbio.common_init(config) == NbioStatus::kOk);
    const uint32_t mst = rig.fake.value(n77::Bif0PcieMstCtrl3::kRegister);
    CHECK(n77::Bif0PcieMstCtrl3::kCiSwusMaxReadRequestSizeMode.take(mst) == 1 && n77::Bif0PcieMstCtrl3::kCiSwusMaxReadRequestSizePriv.take(mst) == 1);
    CHECK(rig.fake.value(n77::RccDev0Epf5Strap4::kRegister) == (rev == 0 ? ~(1u << 23) : 0xFFFFFFFF));   // 7.7.1 keeps bit 23
    CHECK(rig.fake.value(n77::BifBx0RemapHdpMemFlushCntl::kRegister) == 0x7F000 && rig.fake.value(n77::RccDev0Epf00RccDoorbellAperEn::kRegister) == 1);
  }
  Rig rig(NbioModel::kNbio711);
  CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
  rig.fake.set(n711::RccDev0Epf5Strap4::kRegister, 0xFFFFFFFF);
  config.nbio = {7, 11, 2};
  CHECK(rig.nbio.common_init(config) == NbioStatus::kOk);
  CHECK(rig.fake.value(n711::RccDev0Epf5Strap4::kRegister) == ~(1u << 23));
  CHECK(rig.fake.value(n711::BifBx0RemapHdpMemFlushCntl::kRegister) == 0x7F000);   // segment 5: through the PCIe pair
  // 7.11.4 / 7.11.5: their init registers are not indexed: refused, nothing written.
  for (const NbioModel model : {NbioModel::kNbif631, NbioModel::kNbio7115, NbioModel::kUnknown}) {
    Rig none(model);
    (void)none.nbio.configure_indirect();
    CHECK(none.nbio.common_init(config) == NbioStatus::kAbsent && none.fake.total_writes() == 0);
    CHECK(none.nbio.register_init(config.nbio) == NbioStatus::kAbsent && none.nbio.restore_fb_enable() == NbioStatus::kAbsent);
  }
  // FB enable after PrepareMp1ForUnload; the late self-ring aperture.
  rig.fake.set(n711::BifBx1BifFbEn::kRegister, 0);
  CHECK(rig.nbio.restore_fb_enable() == NbioStatus::kOk && rig.fake.value(n711::BifBx1BifFbEn::kRegister) == 3);
  CHECK(rig.nbio.set_selfring_aperture(true, 0x0000001234560000ull) == NbioStatus::kOk);
  CHECK(rig.fake.value(n711::BifBxPf1DoorbellSelfringGpaAperBaseLow::kRegister) == 0x34560000 &&
        rig.fake.value(n711::BifBxPf1DoorbellSelfringGpaAperBaseHigh::kRegister) == 0x12 &&
        rig.fake.value(n711::BifBxPf1DoorbellSelfringGpaAperCntl::kRegister) == 3);
  CHECK(rig.nbio.set_selfring_aperture(false, 0) == NbioStatus::kOk && rig.fake.value(n711::BifBxPf1DoorbellSelfringGpaAperCntl::kRegister) == 0);
  CHECK(rig.nbio.enable_doorbell_aperture(false) == NbioStatus::kOk && rig.fake.value(n711::RccDev0Epf00RccDoorbellAperEn::kRegister) == 0);
  // A misaligned or oversized hole.
  const size_t before = rig.fake.total_writes();
  CHECK(rig.nbio.remap_hdp(0x7F002) == NbioStatus::kBadValue && rig.nbio.remap_hdp(0x80000) == NbioStatus::kBadValue);
  CHECK(rig.fake.total_writes() == before);
}

void test_routing_s2a() {
  Rig rig(NbioModel::kNbio43);
  CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
  CHECK(rig.nbio.route_cp() == NbioStatus::kOk);
  CHECK(rig.fake.value(n43::S2aDoorbellEntry0Ctrl::kRegister) == 0x30000007 && rig.fake.value(n43::S2aDoorbellEntry3Ctrl::kRegister) == 0x3000000D);
  // SDMA: first slot 0x200 (index 0x100), two instances: size 40. FENCE_ENABLE, set before, survives.
  rig.fake.set(n43::S2aDoorbellEntry2Ctrl::kRegister, 1u << 6);
  CHECK(rig.nbio.route_sdma(doorbell::slot(doorbell::kSdma0), 2) == NbioStatus::kOk);
  const uint32_t e2 = rig.fake.value(n43::S2aDoorbellEntry2Ctrl::kRegister);
  CHECK(e2 == (s2a::entry(0xE, 0x200, 40, 3) | 1u << 6));
  CHECK(s2a::kAwid.take(e2) == 0xE && s2a::kRangeOffset.take(e2) == 0x200 && s2a::kRangeSize.take(e2) == 40 && s2a::kAwaddr3128.take(e2) == 3);
  CHECK(rig.nbio.route_sdma(0x200, 0) == NbioStatus::kOk && rig.fake.value(n43::S2aDoorbellEntry2Ctrl::kRegister) == (e2 & ~(1u | 0xFFu << 17)));
  // IH: entry 1, size 8 on NBIO 4.3.
  CHECK(rig.nbio.route_ih(doorbell::slot(doorbell::kIhRing0), true) == NbioStatus::kOk);
  CHECK(rig.fake.value(n43::S2aDoorbellEntry1Ctrl::kRegister) == s2a::entry(0, 0x2F0, 8, 0));
  // VCN 0 / 1: entries 4 / 5.
  CHECK(rig.nbio.route_vcn(0, doorbell::slot(doorbell::kVcnFirst), true) == NbioStatus::kOk &&
        rig.fake.value(n43::S2aDoorbellEntry4Ctrl::kRegister) == s2a::entry(4, 0x310, 8, 4));
  CHECK(rig.nbio.route_vcn(1, 0x318, true) == NbioStatus::kOk && rig.fake.value(n43::S2aDoorbellEntry5Ctrl::kRegister) == s2a::entry(7, 0x318, 8, 7));
  CHECK(rig.nbio.route_vpe(0x320, 2, true) == NbioStatus::kAbsent);
  // Bad values change nothing.
  const size_t before = rig.fake.total_writes();
  CHECK(rig.nbio.route_sdma(0x400, 1) == NbioStatus::kBadValue && rig.nbio.route_sdma(0x200, 3) == NbioStatus::kBadValue);
  CHECK(rig.nbio.route_ih(0x400, true) == NbioStatus::kBadValue && rig.nbio.route_vcn(2, 0, true) == NbioStatus::kBadValue);
  CHECK(rig.fake.total_writes() == before);
  // NBIO 7.11.5 routes by S2A but its entries are not indexed.
  Rig n1115(NbioModel::kNbio7115);
  CHECK(n1115.nbio.route_cp() == NbioStatus::kAbsent && n1115.nbio.route_ih(0x2F0, true) == NbioStatus::kAbsent);
  CHECK(n1115.fake.total_writes() == 0);
}

void test_routing_gdc() {
  Rig rig(NbioModel::kNbio77);
  CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
  const size_t before = rig.fake.total_writes();
  CHECK(rig.nbio.route_cp() == NbioStatus::kNotApplicable && rig.fake.total_writes() == before);   // no CP range register
  CHECK(rig.nbio.route_sdma(0x200, 1) == NbioStatus::kOk);
  using R = n77::Gdc0BifCsdmaDoorbellRange;
  CHECK(rig.fake.port_value(R::kRegister) == (R::kOffset.place(0x200) | R::kSize.place(20)));
  CHECK(rig.fake.port_writes().size() == 1 && rig.fake.indirect_writes().empty());   // the PCIe-port pair, not the PCIe pair
  rig.fake.set_port(n77::Gdc0BifIhDoorbellRange::kRegister, 1u << 31);
  CHECK(rig.nbio.route_ih(0x2F0, true) == NbioStatus::kOk);
  CHECK(rig.fake.port_value(n77::Gdc0BifIhDoorbellRange::kRegister) ==
        (1u << 31 | n77::Gdc0BifIhDoorbellRange::kOffset.place(0x2F0) | n77::Gdc0BifIhDoorbellRange::kSize.place(2)));
  CHECK(rig.nbio.route_ih(0x2F0, false) == NbioStatus::kOk &&
        rig.fake.port_value(n77::Gdc0BifIhDoorbellRange::kRegister) == (1u << 31 | n77::Gdc0BifIhDoorbellRange::kOffset.place(0x2F0)));
  CHECK(rig.nbio.route_vcn(0, 0x310, true) == NbioStatus::kOk &&
        n77::Gdc0BifVcn0DoorbellRange::kSize.take(rig.fake.port_value(n77::Gdc0BifVcn0DoorbellRange::kRegister)) == 8);
  CHECK(rig.nbio.route_vcn(1, 0x318, true) == NbioStatus::kAbsent && rig.nbio.route_vpe(0x320, 2, true) == NbioStatus::kAbsent);
  CHECK(rig.nbio.route_ih(0x400, true) == NbioStatus::kBadValue);   // offset is 10 bits
  // 7.11: VCN 1 and VPE.
  Rig r711(NbioModel::kNbio711);
  CHECK(r711.nbio.configure_indirect() == NbioStatus::kOk);
  CHECK(r711.nbio.route_vpe(0x320, 2, true) == NbioStatus::kOk &&
        r711.fake.port_value(n711::Gdc0BifVpeDoorbellRange::kRegister) ==
            (n711::Gdc0BifVpeDoorbellRange::kOffset.place(0x320) | n711::Gdc0BifVpeDoorbellRange::kSize.place(2)));
  CHECK(r711.nbio.route_vcn(1, 0x318, true) == NbioStatus::kOk && r711.fake.port_value(n711::Gdc0BifVcn1DoorbellRange::kRegister) != 0);
  // Without the pair configured, the port space is refused.
  Rig cold(NbioModel::kNbio711);
  CHECK(cold.nbio.route_ih(0x2F0, true) == NbioStatus::kAbsent && cold.fake.total_writes() == 0);
}

void test_hdp() {
  uint32_t bit = 0;
  CHECK(hdp_flush_bit(HdpClient::kGfx, 1, &bit) && bit == 2);
  CHECK(hdp_flush_bit(HdpClient::kCompute, 0, &bit) && bit == 4 && hdp_flush_bit(HdpClient::kCompute, 3, &bit) && bit == 0x20);
  CHECK(hdp_flush_bit(HdpClient::kSdma, 1, &bit) && bit == 0x800);
  CHECK(!hdp_flush_bit(HdpClient::kGfx, 2, &bit) && !hdp_flush_bit(HdpClient::kCompute, 4, &bit) && !hdp_flush_bit(HdpClient::kSdma, 2, &bit));

  Rig rig(NbioModel::kNbio43);
  CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
  rig.fake.bar.poke(FakeAmdNavi3xNbio::kBarBytes - 4, 0);
  HdpFlushPolicy policy;
  policy.remapped = true;
  CHECK(rig.nbio.hdp_flush(policy) == HdpResult::kFlushed);
  const std::vector<drivertest::RegisterModel::Access> a = rig.fake.bar.accesses();
  CHECK(a.size() >= 2 && a[a.size() - 2].write && a[a.size() - 2].offset == kHdpRemapByte && a[a.size() - 2].value == 0);
  CHECK(!a.back().write && a.back().offset == FakeAmdNavi3xNbio::byte(n43::RccDev0Epf0RccConfigMemsize::kRegister));
  policy.remapped = false;
  CHECK(rig.nbio.hdp_flush(policy) == HdpResult::kFlushed);
  CHECK(rig.fake.bar.writes().back().offset == FakeAmdNavi3xNbio::byte(n43::BifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl::kRegister));
  policy.skip = true;
  const size_t before = rig.fake.total_writes();
  CHECK(rig.nbio.hdp_flush(policy) == HdpResult::kNotNeeded && rig.fake.total_writes() == before);
  CHECK(AmdNavi3xNbio::hdp_invalidate() == HdpResult::kNotNeeded);
  Rig none(NbioModel::kNbif631);
  CHECK(none.nbio.hdp_flush(HdpFlushPolicy{}) == HdpResult::kFailed);

  // On a compute ring: WAIT_REG_MEM write-then-wait on REQ / DONE with CP2 << pipe, interval 0x20.
  uint32_t words[16] = {};
  amd_core::AmdCorePm4Writer pm4(ArrayView<uint32_t>(words, 16), amd_core::CpGeneration::kGfx11);
  CHECK(rig.nbio.emit_hdp_flush(pm4, HdpClient::kCompute, 1));
  CHECK(pm4.written() == 7 && ((words[0] >> 8) & 0xFF) == 0x3C);
  CHECK(words[2] == FakeAmdNavi3xNbio::word(n43::BifBxPf0GpuHdpFlushReq::kRegister) &&
        words[3] == FakeAmdNavi3xNbio::word(n43::BifBxPf0GpuHdpFlushDone::kRegister));
  CHECK(words[4] == 8 && words[5] == 8 && words[6] == 0x20);
  amd_core::AmdCorePm4Writer refused(ArrayView<uint32_t>(words, 16), amd_core::CpGeneration::kGfx11);
  CHECK(!rig.nbio.emit_hdp_flush(refused, HdpClient::kGfx, 2) && !refused.ok());
  amd_core::AmdCorePm4Writer sdma_on_pm4(ArrayView<uint32_t>(words, 16), amd_core::CpGeneration::kGfx11);
  CHECK(!rig.nbio.emit_hdp_flush(sdma_on_pm4, HdpClient::kSdma, 0) && !sdma_on_pm4.ok());
  // SDMA: POLL_REGMEM with HDP_FLUSH, done << 2 then request << 2, reference = mask = SDMA1.
  uint32_t sdma_words[16] = {};
  amd_core::AmdCoreSdmaWriter sdma(ArrayView<uint32_t>(sdma_words, 16), amd_core::SdmaVersion::k6);
  CHECK(rig.nbio.emit_hdp_flush(sdma, 1) && sdma.written() == 6);
  CHECK(sdma_words[1] == FakeAmdNavi3xNbio::word(n43::BifBxPf0GpuHdpFlushDone::kRegister) << 2 &&
        sdma_words[2] == FakeAmdNavi3xNbio::word(n43::BifBxPf0GpuHdpFlushReq::kRegister) << 2);
  CHECK(sdma_words[3] == 0x800 && sdma_words[4] == 0x800 && (sdma_words[0] & (1u << 26)));
  amd_core::AmdCoreSdmaWriter sdma_bad(ArrayView<uint32_t>(sdma_words, 16), amd_core::SdmaVersion::k6);
  CHECK(!rig.nbio.emit_hdp_flush(sdma_bad, 2) && !sdma_bad.ok());
}

void test_memsize_and_reset_check() {
  Rig rig(NbioModel::kNbio77);
  uint32_t mib = 0;
  rig.fake.set(n77::RccDev0Epf00RccConfigMemsize::kRegister, 0xFFFFFFFF);
  CHECK(rig.nbio.memsize_mib(&mib) == NbioStatus::kNotApplicable);
  rig.fake.set(n77::RccDev0Epf00RccConfigMemsize::kRegister, 2048);
  CHECK(rig.nbio.memsize_mib(&mib) == NbioStatus::kOk && mib == 2048);
  Rig none(NbioModel::kNbif631);
  CHECK(none.nbio.memsize_mib(&mib) == NbioStatus::kAbsent);

  // MP0_SMN_C2PMSG_81 at MP0 segment 0 + 0x91.
  constexpr uint32_t kMp0 = 0x16000;
  const uint64_t at = uint64_t{kMp0 + AmdNavi3xNbio::kMp0C2pmsg81} * 4;
  CHECK(AmdNavi3xNbio::needs_reset_before_init(rig.mmio, kMp0, false, rig.time).value_or(true) == false);
  rig.fake.bar.poke(at, 0x8000);
  CHECK(AmdNavi3xNbio::needs_reset_before_init(rig.mmio, kMp0, false, rig.time).value_or(false));
  // S3: unchanged over 100 ms, then one that changes after 50 ms.
  const uint64_t t0 = rig.time.now_us();
  CHECK(AmdNavi3xNbio::needs_reset_before_init(rig.mmio, kMp0, true, rig.time).value_or(true) == false && rig.time.now_us() - t0 == 100'000);
  rig.time.at(50'000, [&] { rig.fake.bar.poke(at, 0x8001); });
  CHECK(AmdNavi3xNbio::needs_reset_before_init(rig.mmio, kMp0, true, rig.time).value_or(false));
  // An impossible segment base: no answer (not "no reset needed").
  CHECK(!AmdNavi3xNbio::needs_reset_before_init(rig.mmio, 0xFFFFFFF0, false, rig.time).has_value());
}

void test_kernel_rings() {
  amd_core::RingConfig c;
  CHECK(kernel_ring_config(KernelRing::kGfx, 0, &c) && c.type == amd_core::RingType::kGfx && c.doorbell_slot == 0x116 && c.doorbell_64 &&
        c.use_doorbell && c.wptr_64);
  CHECK(kernel_ring_config(KernelRing::kGfx, 1, &c) && c.doorbell_slot == 0x118);
  CHECK(kernel_ring_config(KernelRing::kCompute, 7, &c) && c.type == amd_core::RingType::kCompute && c.doorbell_slot == 0x14);
  CHECK(kernel_ring_config(KernelRing::kMesScheduler, 0, &c) && c.type == amd_core::RingType::kMes && c.doorbell_slot == 0x16);
  CHECK(kernel_ring_config(KernelRing::kMesKiq, 0, &c) && c.type == amd_core::RingType::kKiq && c.doorbell_slot == 0x18);
  CHECK(kernel_ring_config(KernelRing::kSdma, 1, &c) && c.type == amd_core::RingType::kSdma && c.doorbell_slot == 0x214);
  CHECK(!kernel_ring_config(KernelRing::kGfx, 2, &c) && !kernel_ring_config(KernelRing::kCompute, 8, &c) &&
        !kernel_ring_config(KernelRing::kMesKiq, 1, &c) && !kernel_ring_config(KernelRing::kSdma, 2, &c));
  const amd_core::IhDoorbells ih = ih_doorbell_slots();
  CHECK(ih.ring0 == 0x2F0 && ih.ring1 == 0x2F2 && ih.retry_cam == 0x2F4);

  // The write rules (6), through AmdCoreRing: the shadow first, then one 64-bit doorbell write; SDMA publishes the pointer in bytes.
  FakeDriverTime time;
  drivertest::RegisterModel bar("bar", 0x100000), doorbells("doorbells", 0x2000);
  amd_core::AmdCoreMmio mmio(bar, time);
  std::vector<uint32_t> wb_memory(amd_core::AmdCoreWriteback::kWords);
  amd_core::AmdCoreWriteback writeback(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), 0x100000);
  for (const KernelRing kind : {KernelRing::kCompute, KernelRing::kSdma}) {
    CHECK(kernel_ring_config(kind, 1, &c));
    std::vector<uint32_t> ring_words(1024);
    amd_core::AmdCoreRing ring(c, ArrayView<uint32_t>(ring_words.data(), ring_words.size()), 0x200000, writeback, mmio, &doorbells);
    CHECK(ring.init() == amd_core::RingError::kNone);
    uint32_t start = 0;
    CHECK(ring.begin(5, &start) == amd_core::RingError::kNone);
    ring.commit(5);
    const uint64_t wptr = ring.write_pointer();
    const uint64_t expected = kind == KernelRing::kSdma ? wptr << 2 : wptr;
    CHECK(writeback.read64(ring.wptr_slot()) == expected);
    const std::vector<drivertest::RegisterModel::Access> a = doorbells.accesses();
    CHECK(!a.empty() && a.back().write && a.back().bytes == 8 && a.back().offset == uint64_t{c.doorbell_slot} * 4 && a.back().value == expected);
  }
}

}  // namespace

// 15.3 "Common blocks": NBIO medium-grain clock gating (CPM_CONTROL) and light sleep (PCIE_CNTL2.SLV_MEM_LS_EN).
void test_clock_gating() {
  constexpr uint32_t kGates = 1u << 0 | 1u << 1 | 1u << 5 | 1u << 6 | 1u << 7 | 1u << 8;
  constexpr uint32_t kLs = 1u << 16;
  {
    // Phoenix on NBIO 7.7: both flags. Unrelated bits are kept; disable clears exactly the gates.
    Rig rig(NbioModel::kNbio77);
    CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
    rig.fake.set(n77::Bif0CpmControl::kRegister, 1u << 2 | 1u << 9);
    CHECK(rig.nbio.set_clock_gating(chip_info(Chip::kPhoenix1), true) == NbioStatus::kOk);
    CHECK(rig.fake.value(n77::Bif0CpmControl::kRegister) == (kGates | 1u << 2 | 1u << 9));
    CHECK(rig.fake.value(n77::Bif0PcieCntl2::kRegister) == kLs);
    CHECK(rig.nbio.set_clock_gating(chip_info(Chip::kPhoenix1), false) == NbioStatus::kOk);
    CHECK(rig.fake.value(n77::Bif0CpmControl::kRegister) == (1u << 2 | 1u << 9) && rig.fake.value(n77::Bif0PcieCntl2::kRegister) == 0);
  }
  {
    // Strix Point on NBIO 7.11: the USB4 pair.
    Rig rig(NbioModel::kNbio711);
    CHECK(rig.nbio.configure_indirect() == NbioStatus::kOk);
    CHECK(rig.nbio.set_clock_gating(chip_info(Chip::kStrixPoint), true) == NbioStatus::kOk);
    CHECK(rig.fake.value(n711::BifBif256Ci256Rc3x4Usb4CpmControl::kRegister) == kGates);
    CHECK(rig.fake.value(n711::BifBif256Ci256Rc3x4Usb4PcieCntl2::kRegister) == kLs);
  }
  {
    // Navi 31 has no BIF flags; NBIO 7.11.5 has no NBIO clock gating; 7.11.4 has no index; without the pair nothing is reachable.
    Rig n31(NbioModel::kNbio43);
    CHECK(n31.nbio.configure_indirect() == NbioStatus::kOk);
    CHECK(n31.nbio.set_clock_gating(chip_info(Chip::kNavi31), true) == NbioStatus::kNotApplicable && n31.fake.indirect_writes().empty());
    Rig n7115(NbioModel::kNbio7115);
    CHECK(n7115.nbio.set_clock_gating(chip_info(Chip::kGfx1170), true) == NbioStatus::kNotApplicable);
    Rig nbif(NbioModel::kNbif631);
    CHECK(nbif.nbio.set_clock_gating(chip_info(Chip::kGc1154), true) == NbioStatus::kAbsent && nbif.fake.total_writes() == 0);
    Rig cold(NbioModel::kNbio77);
    CHECK(cold.nbio.set_clock_gating(chip_info(Chip::kPhoenix1), true) == NbioStatus::kAbsent && cold.fake.total_writes() == 0 &&
          cold.fake.indirect_writes().empty());
  }
}

int main() {
  test_register_sets();
  test_indirect();
  test_common_init_nbio43();
  test_common_init_apus();
  test_routing_s2a();
  test_routing_gdc();
  test_hdp();
  test_memsize_and_reset_check();
  test_kernel_rings();
  test_clock_gating();
  if (g_failed) {
    printf("AmdNavi3xNbioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xNbioTest: all passed\n");
  return 0;
}
