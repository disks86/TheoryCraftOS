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

// Identification of the Skylake-and-later display (IntelDisplaySklPlatform, document sections 1.1-1.5, 3.2, 8.2) against a register
// model: the PCI ID tables, revision and GMD_ID steppings, the capability table, every fuse register, a device that reads all-ones,
// the port -> PHY rules, PCH detection and the DMC file names. Also spot-checks generated register offsets against the companion.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t gmd(uint32_t arch, uint32_t release, uint32_t step) { return (arch << 22) | (release << 14) | step; }

void test_generated_registers() {
  // A few offsets and fields from the Registers / PhyRegisters companions.
  static_assert(reg::kDcStateEn == 0x45504);
  static_assert(reg::kGmdIdDisplay == 0x510A0);
  static_assert(reg::kSklDfsm == 0x51000);
  static_assert(reg::kDcStateDebug == 0x45520);
  static_assert(reg::kDmcFqW2PtsCfgSel == 0x8F240);
  static_assert(reg::ClkgateDisPslExt(2) == 0x46554);
  static_assert(reg::MtlPipedmcGatingDis(1) == 1u << 14);
  static_assert(reg::kGmdIdDisplayArchMask.mask() == 0xFFC00000u);
  static_assert(phy::kPicaPhyConfigControl == 0x16FE68);
  CHECK(reg::kSklDfsmPipeCDisable.mask() == 1u << 28);
  CHECK(reg::kTglDfsmPipeDDisable.mask() == 1u << 22);
}

void test_pci_ids() {
  PciIdentity id = identify_pci(0x1916);
  CHECK(id.platform == Platform::Skylake && id.ult && !id.ulx);
  id = identify_pci(0x191E);
  CHECK(id.platform == Platform::Skylake && id.ulx);
  CHECK(identify_pci(0x3EA0).subplatform == Subplatform::WhiskeyLake);
  CHECK(identify_pci(0x8A51).platform == Platform::IceLake && !identify_pci(0x8A51).has_port_f);
  CHECK(identify_pci(0x8A52).has_port_f);
  CHECK(identify_pci(0x9A49).subplatform == Subplatform::TigerLakeUy);
  CHECK(identify_pci(0xA780).platform == Platform::AlderLakeS && identify_pci(0xA780).subplatform == Subplatform::RaptorLakeS);
  CHECK(identify_pci(0x46D0).subplatform == Subplatform::AlderLakeN);
  CHECK(identify_pci(0x56A0).platform == Platform::Dg2 && identify_pci(0x56A0).discrete);
  CHECK(identify_pci(0x7D41).subplatform == Subplatform::ArrowLake && identify_pci(0x7D41).gmd_id);
  CHECK(identify_pci(0xE20B).platform == Platform::Battlemage && identify_pci(0xE20B).discrete);
  CHECK(identify_pci(0xFD80).subplatform == Subplatform::WildcatLake);
  CHECK(identify_pci(0xD750).platform == Platform::NovaLake);
  CHECK(identify_pci(0x0000).platform == Platform::Unknown);
  CHECK(identify_pci(0x1234).platform == Platform::Unknown);
}

void test_steppings() {
  CHECK(stepping_from_revision(Platform::Skylake, Subplatform::None, 6) == step('G', 0));
  CHECK(stepping_from_revision(Platform::Skylake, Subplatform::None, 8) == step('J', 0));   // unknown: the next known entry
  CHECK(stepping_from_revision(Platform::Skylake, Subplatform::None, 0x20).future);         // past the table
  CHECK(!stepping_from_revision(Platform::CoffeeLake, Subplatform::None, 0).known());        // no table
  CHECK(stepping_from_revision(Platform::TigerLake, Subplatform::TigerLakeUy, 3) == step('D', 0));
  CHECK(stepping_from_revision(Platform::AlderLakeS, Subplatform::RaptorLakeS, 4) == step('D', 0));
  CHECK(stepping_from_revision(Platform::AlderLakeP, Subplatform::AlderLakeN, 0) == step('D', 0));
  CHECK(stepping_from_gmd(0) == step('A', 0));
  CHECK(stepping_from_gmd(5) == step('B', 1));
  CHECK(stepping_from_gmd(63) == step('P', 3));
  CHECK(step('B', 1).code() > step('A', 3).code());
}

void test_skylake_fuses() {
  RegisterModel r("mmio", 0x200000);
  DisplayInfo info;
  CHECK(identify(r, 0x1916, 7, &info) == IdentifyStatus::Ok);
  CHECK(info.platform == Platform::Skylake && info.version == 9 && info.ult);
  CHECK(info.stepping == step('H', 0));
  CHECK(info.pipe_mask == 7 && info.has_port(kPortE) && !info.has_port(kPortF));
  CHECK(info.planes_per_pipe[kPipeC] == 2 && info.scalers_per_pipe[kPipeC] == 1 && info.planes_per_pipe[kPipeA] == 3);
  CHECK(info.reference_khz == 24000 && info.dbuf_blocks == 892);
  CHECK(r.read_count(reg::kGmdIdDisplay) == 0);   // not read before version 14
  CHECK(r.writes().empty());                      // identify() writes nothing
  // Pipe C fused off, HDCP off, PM (FBC) off, CD clock limit 2.
  r.poke(reg::kSklDfsm, (1u << 28) | (1u << 25) | (1u << 27) | (2u << 23));
  CHECK(identify(r, 0x1916, 7, &info) == IdentifyStatus::Ok);
  CHECK(info.pipe_mask == 3 && !info.has_transcoder(kTranscoderC) && info.planes_per_pipe[kPipeC] == 0 && info.scalers_per_pipe[kPipeC] == 0);
  CHECK(!info.has_hdcp && info.fbc_mask == 0 && info.cdclk_limit_code == 2);
  // Every pipe fused: no display.
  r.poke(reg::kSklDfsm, (1u << 31) | (1u << 30) | (1u << 21) | (1u << 28));
  CHECK(identify(r, 0x1916, 7, &info) == IdentifyStatus::NoDisplay);
  // A device that reads all-ones.
  r.set_dead(true);
  CHECK(identify(r, 0x1916, 7, &info) == IdentifyStatus::DeviceNotAnswering);
  CHECK(identify(r, 0x1234, 0, &info) == IdentifyStatus::UnknownDevice);
}

void test_ice_lake_strap_and_dmc_fuse() {
  RegisterModel r("mmio", 0x200000);
  DisplayInfo info;
  r.poke(reg::kSklDssm, 1u << 29);   // 19.2 MHz
  CHECK(identify(r, 0x8A51, 7, &info) == IdentifyStatus::Ok);
  CHECK(info.version == 11 && info.reference_khz == 19200 && !info.has_port(kPortF) && info.has_dmc && info.has_dsc);
  r.poke(reg::kSklDssm, 2u << 29);
  r.poke(reg::kSklDfsm, (1u << 23) | (1u << 7));   // DMC and DSC fused
  CHECK(identify(r, 0x8A52, 7, &info) == IdentifyStatus::Ok);
  CHECK(info.reference_khz == 38400 && info.has_port(kPortF) && !info.has_dmc && !info.has_dsc);
  r.poke(reg::kSklDssm, 5u << 29);   // a strap with no meaning
  CHECK(identify(r, 0x8A52, 7, &info) == IdentifyStatus::UnknownDisplayVersion);
}

void test_tiger_lake_and_alder_lake() {
  RegisterModel r("mmio", 0x200000);
  DisplayInfo info;
  CHECK(identify(r, 0x9A49, 1, &info) == IdentifyStatus::Ok);
  CHECK(info.version == 12 && info.pipe_mask == 0xF && info.stepping == step('C', 0));
  r.poke(reg::kSklDfsm, 1u << 22);   // pipe D fused (version 12+)
  CHECK(identify(r, 0x9A49, 1, &info) == IdentifyStatus::Ok);
  CHECK(info.pipe_mask == 7);
  // Wa_14011765242: Alder Lake-S A0 has no scalers, B0 has two.
  r.poke(reg::kSklDfsm, 0);
  CHECK(identify(r, 0x4680, 0, &info) == IdentifyStatus::Ok);
  CHECK(info.scalers_per_pipe[kPipeA] == 0);
  CHECK(identify(r, 0x4680, 4, &info) == IdentifyStatus::Ok);
  CHECK(info.scalers_per_pipe[kPipeA] == 2);
  // DG2: discrete, so GU_CNTL_PROTECTED.DEPRESENT is read; clear means no display.
  CHECK(identify(r, 0x56A0, 8, &info) == IdentifyStatus::NoDisplay);
  r.poke(reg::kGuCntlProtected, 1u << 9);
  CHECK(identify(r, 0x56A0, 8, &info) == IdentifyStatus::Ok);
  CHECK(info.platform == Platform::Dg2 && info.version == 13 && info.reference_khz == 38400 && info.has_port(kPortDXelpd));
}

void test_gmd_id() {
  RegisterModel r("mmio", 0x200000);
  DisplayInfo info;
  r.poke(reg::kGuCntlProtected, 1u << 9);
  // Meteor Lake: 14.0, step B0.
  r.poke(reg::kGmdIdDisplay, gmd(14, 0, 4));
  CHECK(identify(r, 0x7D55, 0, &info) == IdentifyStatus::Ok);
  CHECK(info.version == 14 && info.release == 0 && info.stepping == step('B', 0) && info.reference_khz == 38400);
  CHECK(port_phy_kind(info, kPortA) == PhyKind::C10 && port_phy_kind(info, 3) == PhyKind::C20);
  // GMD_ID 0: no display. An unknown pair, and a pair that disagrees with the PCI ID.
  r.poke(reg::kGmdIdDisplay, 0);
  CHECK(identify(r, 0x7D55, 0, &info) == IdentifyStatus::NoDisplay);
  r.poke(reg::kGmdIdDisplay, gmd(15, 0, 0));
  CHECK(identify(r, 0x7D55, 0, &info) == IdentifyStatus::UnknownDisplayVersion);
  r.poke(reg::kGmdIdDisplay, gmd(20, 0, 0));
  CHECK(identify(r, 0x7D55, 0, &info) == IdentifyStatus::UnknownDisplayVersion);
  // DEPRESENT clear on a version 14+ part.
  r.poke(reg::kGmdIdDisplay, gmd(14, 0, 0));
  r.poke(reg::kGuCntlProtected, 0);
  CHECK(identify(r, 0x7D55, 0, &info) == IdentifyStatus::NoDisplay);
  r.poke(reg::kGuCntlProtected, 1u << 9);
  // Lunar Lake: DE_CAP removes DSC and limits scalers to one; DBUF overlap detection follows the fuse.
  r.poke(reg::kGmdIdDisplay, gmd(20, 0, 0));
  r.poke(reg::kXe2lpdDeCap, (1u << 28) | (1u << 26) | (2u << 30));
  CHECK(identify(r, 0x6420, 0, &info) == IdentifyStatus::Ok);
  CHECK(!info.has_dsc && info.scalers_per_pipe[kPipeA] == 1 && info.lut_3d_capability == 2 && info.dbuf_overlap_detection && info.has_cmtg);
  r.poke(reg::kSklDfsm, 1u << 3);
  CHECK(identify(r, 0x6420, 0, &info) == IdentifyStatus::Ok);
  CHECK(!info.dbuf_overlap_detection);
  r.poke(reg::kSklDfsm, 0);
  r.poke(reg::kXe2lpdDeCap, 0);
  // Panther Lake: eDP on the Type-C PHY of port B.
  r.poke(reg::kGmdIdDisplay, gmd(30, 0, 0));
  r.poke(phy::kPicaPhyConfigControl, 1u << 31);
  CHECK(identify(r, 0xB080, 0, &info) == IdentifyStatus::Ok);
  CHECK(info.edp_on_type_c && phy_is_type_c(info, kPhyB) && port_to_tc(info, kPortB) == 0xFF);
  // Wildcat Lake is 30.02; 30.00 on a Wildcat Lake ID disagrees.
  r.poke(reg::kGmdIdDisplay, gmd(30, 0, 0));
  CHECK(identify(r, 0xFD80, 0, &info) == IdentifyStatus::UnknownDisplayVersion);
  r.poke(reg::kGmdIdDisplay, gmd(30, 2, 0));
  CHECK(identify(r, 0xFD80, 0, &info) == IdentifyStatus::Ok);
  CHECK(info.pipe_mask == 7 && info.scalers_per_pipe[kPipeA] == 1 && !info.has_cmtg);
  // Nova Lake: the LT PHY on every port.
  r.poke(reg::kGmdIdDisplay, gmd(35, 0, 0));
  CHECK(identify(r, 0xD740, 0, &info) == IdentifyStatus::Ok);
  CHECK(port_phy_kind(info, kPortA) == PhyKind::Lt && port_phy_kind(info, 3) == PhyKind::Lt);
  // All-ones GMD_ID.
  r.set_dead(true);
  CHECK(identify(r, 0xD740, 0, &info) == IdentifyStatus::DeviceNotAnswering);
}

DisplayInfo base(uint16_t id, uint8_t version, uint8_t release = 0, Stepping stepping = {}) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, stepping, &info);
  CHECK(ok);
  return info;
}

void test_ports_and_phys() {
  const DisplayInfo skl = base(0x1916, 9);
  CHECK(port_phy_kind(skl, kPortE) == PhyKind::SkylakeDdi && port_to_phy(skl, kPortE) == kPhyE);
  const DisplayInfo glk = base(0x3184, 10);
  CHECK(port_phy_kind(glk, kPortA) == PhyKind::BroxtonDpio);
  const DisplayInfo icl = base(0x8A52, 11);
  CHECK(port_phy_kind(icl, kPortA) == PhyKind::Combo && port_phy_kind(icl, kPortC) == PhyKind::Mg && port_to_tc(icl, kPortC) == 0 && port_to_tc(icl, kPortB) == 0xFF);
  const DisplayInfo ehl = base(0x4541, 11);
  CHECK(port_to_phy(ehl, kPortD) == kPhyA);
  const DisplayInfo tgl = base(0x9A49, 12);
  CHECK(port_phy_kind(tgl, 3) == PhyKind::Dekel && port_to_tc(tgl, 3) == 0 && port_to_tc(tgl, 8) == 5);
  const DisplayInfo rkl = base(0x4C8A, 12);
  CHECK(port_to_phy(rkl, 3) == kPhyC && phy_is_combo(rkl, kPhyD) && port_phy_kind(rkl, 4) == PhyKind::Combo);
  const DisplayInfo adls = base(0x4680, 12);
  CHECK(port_to_phy(adls, 3) == kPhyB && port_to_phy(adls, 6) == kPhyE && phy_is_combo(adls, kPhyE));
  const DisplayInfo adlp = base(0x46A0, 13);
  CHECK(port_to_phy(adlp, 3) == kPhyF && port_phy_kind(adlp, 3) == PhyKind::Dekel && port_to_tc(adlp, 6) == 3);
  const DisplayInfo dg2 = base(0x56A0, 13);
  CHECK(port_to_phy(dg2, kPortDXelpd) == kPhyD && port_phy_kind(dg2, kPortA) == PhyKind::Synopsys && port_to_tc(dg2, kPortTc1) == 0xFF);
  CHECK(port_phy_kind(dg2, kPortE) == PhyKind::None);   // no such port
  CHECK(port_to_phy(dg2, 99) == kPhyNone);
}

void test_pch() {
  const DisplayInfo cml = base(0x9BC8, 9);
  const IsaBridge cnp[] = {{0x8086, 0x0684, 0, 0}};
  CHECK(detect_pch(cml, ArrayView<const IsaBridge>(cnp), false) == PchType::Cnp);
  const IsaBridge unknown_then_tgp[] = {{0x8086, 0x1234, 0, 0}, {0x1022, 0xA080, 0, 0}, {0x8086, 0xA082, 0, 0}};
  const DisplayInfo tgl = base(0x9A49, 12);
  CHECK(detect_pch(tgl, ArrayView<const IsaBridge>(unknown_then_tgp), false) == PchType::Tgp);
  const IsaBridge q35[] = {{0x8086, 0x2918, 0x1AF4, 0x1100}};
  CHECK(detect_pch(tgl, ArrayView<const IsaBridge>(q35), false) == PchType::Tgp);
  const IsaBridge q35_real[] = {{0x8086, 0x2918, 0x8086, 0x0001}};
  CHECK(detect_pch(tgl, ArrayView<const IsaBridge>(q35_real), false) == PchType::None);
  CHECK(detect_pch(tgl, ArrayView<const IsaBridge>(), true) == PchType::Tgp);
  CHECK(detect_pch(base(0x3184, 10), ArrayView<const IsaBridge>(cnp), false) == PchType::None);
  CHECK(detect_pch(base(0x56A0, 13), ArrayView<const IsaBridge>(cnp), false) == PchType::Dg2);
  CHECK(pch_at_least(PchType::Adp, PchType::Tgp) && !pch_at_least(PchType::Icp, PchType::Tgp));
}

void test_dmc_files() {
  CHECK(dmc_file(base(0x1916, 9)).name.equals("i915/skl_dmc_ver1_27.bin"));
  CHECK(dmc_file(base(0x46A0, 13)).fallback.equals("i915/adlp_dmc_ver2_16.bin"));
  CHECK(dmc_file(base(0x46A0, 13)).max_payload == 0x20000);
  CHECK(dmc_file(base(0xFD80, 30, 2)).name.equals("i915/xe3lpd_3002_dmc.bin"));
  CHECK(dmc_file(base(0x3E9B, 9)).name.equals("i915/kbl_dmc_ver1_04.bin"));
  DisplayInfo none;
  CHECK(dmc_file(none).name.empty());
}

}  // namespace

int main() {
  test_generated_registers();
  test_pci_ids();
  test_steppings();
  test_skylake_fuses();
  test_ice_lake_strap_and_dmc_fuse();
  test_tiger_lake_and_alder_lake();
  test_gmd_id();
  test_ports_and_phys();
  test_pch();
  test_dmc_files();
  if (g_failed) {
    printf("IntelDisplaySklPlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPlatformTest: all passed\n");
  return 0;
}
