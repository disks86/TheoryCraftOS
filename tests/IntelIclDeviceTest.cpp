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

// Identification of the Gen11 unit (docs/Hardware/Intel/Gen11IceLake.md section 1) and the generated register header: the ID table
// against the document's tables, steppings, the platform facts, the registry patterns, and the companion's forcewake column against
// intel_mem's Gen11 range table (two readings of section 6.1).
#include <stdio.h>
#include <set>
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;

static bool same(const char* a, const char* b) {
  while (*a && *a == *b) ++a, ++b;
  return *a == *b;
}

static void test_table() {
  const ArrayView<const IclDeviceId> table = device_table();
  CHECK(table.size() == 26);
  std::set<uint16_t> ids;
  uint32_t icl = 0, ehl = 0, jsl = 0;
  for (const IclDeviceId& e : table) {
    ids.insert(e.device_id);
    icl += e.platform == IclPlatform::IceLake;
    ehl += e.platform == IclPlatform::ElkhartLake;
    jsl += e.platform == IclPlatform::JasperLake;
    CHECK(find_device(e.device_id) == &e);
    CHECK(e.subslices >= 1 && e.subslices <= platform_facts(e.platform).max_subslices);
    CHECK(e.eus_per_subslice >= 4 && e.eus_per_subslice <= 8);
  }
  CHECK(ids.size() == 26);
  CHECK(icl == 15 && ehl == 6 && jsl == 5);
  CHECK(find_device(0x8A4F) == nullptr && find_device(0x9A49) == nullptr && find_device(0) == nullptr);

  // The rows of section 1.
  const IclDeviceId* gt2 = find_device(0x8A52);
  CHECK(gt2 && gt2->gt == GtLevel::Gt2 && gt2->subslices == 8 && gt2->eus_per_subslice == 8 && gt2->l3_banks == 8 && gt2->port_f);
  const IclDeviceId* gt15 = find_device(0x8A5A);
  CHECK(gt15 && gt15->gt == GtLevel::Gt1_5 && gt15->subslices == 6 && gt15->l3_banks == 6);
  const IclDeviceId* gt1 = find_device(0x8A58);
  CHECK(gt1 && gt1->gt == GtLevel::Gt1 && gt1->subslices == 4);
  const IclDeviceId* gt05 = find_device(0x8A71);
  CHECK(gt05 && gt05->gt == GtLevel::Gt0_5 && gt05->subslices == 1 && gt05->l3_banks == 6);
  CHECK(!find_device(0x8A51)->port_f && !find_device(0x8A5D)->port_f && find_device(0x8A50)->port_f);
  const IclDeviceId* unknown = find_device(0x8A70);
  CHECK(unknown && unknown->gt == GtLevel::Unknown && unknown->l3_banks == 0);
  CHECK(find_device(0x4555)->subslices == 2 && find_device(0x4555)->eus_per_subslice == 8);
  CHECK(find_device(0x4557)->subslices == 4 && find_device(0x4557)->eus_per_subslice == 5);
  CHECK(find_device(0x4E61)->platform == IclPlatform::JasperLake && find_device(0x4E61)->eus_per_subslice == 6);
  CHECK(find_device(0x4570)->platform == IclPlatform::ElkhartLake);
}

static void test_media_sysinfo() {
  CHECK(media_sysinfo(*find_device(0x8A52)).l3_kib == 3072 && media_sysinfo(*find_device(0x8A52)).l3_banks == 8);
  CHECK(media_sysinfo(*find_device(0x8A56)).l3_kib == 2304 && media_sysinfo(*find_device(0x8A56)).max_eus == 48);
  CHECK(media_sysinfo(*find_device(0x8A54)).l3_kib == 2304);   // the GT1 entry serves GT1.5 too
  CHECK(media_sysinfo(*find_device(0x8A71)).max_eus == 8 && media_sysinfo(*find_device(0x8A71)).l3_banks == 6);
  CHECK(media_sysinfo(*find_device(0x4571)).l3_kib == 1280 && media_sysinfo(*find_device(0x4571)).max_eus == 32);
  CHECK(media_sysinfo(*find_device(0x4555)).max_eus == 16 && media_sysinfo(*find_device(0x4E55)).max_eus == 16);
  CHECK(media_sysinfo(*find_device(0x4E71)).l3_banks == 4);
}

static void test_steppings() {
  CHECK(stepping_of(IclPlatform::IceLake, 7) == Stepping::D0);
  CHECK(stepping_of(IclPlatform::IceLake, 6) == Stepping::PreProduction);
  CHECK(stepping_of(IclPlatform::IceLake, 0) == Stepping::PreProduction);
  CHECK(stepping_of(IclPlatform::IceLake, 8) == Stepping::Unknown);
  CHECK(stepping_of(IclPlatform::ElkhartLake, 0) == Stepping::A0);
  CHECK(stepping_of(IclPlatform::JasperLake, 1) == Stepping::B0);
  CHECK(stepping_of(IclPlatform::JasperLake, 2) == Stepping::Unknown);
  CHECK(!revision_supported(IclPlatform::IceLake, 3) && revision_supported(IclPlatform::IceLake, 7));
  CHECK(revision_supported(IclPlatform::ElkhartLake, 0));
  CHECK(needs_wa_1607087056(IclPlatform::IceLake, Stepping::D0));
  CHECK(needs_wa_1607087056(IclPlatform::ElkhartLake, Stepping::A0) && !needs_wa_1607087056(IclPlatform::ElkhartLake, Stepping::B0));
  CHECK(!needs_wa_1607087056(IclPlatform::JasperLake, Stepping::B0) && needs_wa_1607087056(IclPlatform::JasperLake, Stepping::A0));
  CHECK(needs_wa_22010492432(IclPlatform::ElkhartLake, Stepping::B0) && !needs_wa_22010492432(IclPlatform::ElkhartLake, Stepping::A0));
  CHECK(!needs_wa_22010492432(IclPlatform::JasperLake, Stepping::B0) && !needs_wa_22010492432(IclPlatform::IceLake, Stepping::D0));
  CHECK(stepping_name(Stepping::B0)[0] == 'B');
}

static void test_facts() {
  const IclPlatformFacts& icl = platform_facts(IclPlatform::IceLake);
  const IclPlatformFacts& ehl = platform_facts(IclPlatform::ElkhartLake);
  const IclPlatformFacts& jsl = platform_facts(IclPlatform::JasperLake);
  CHECK(icl.engines == 0x1F && ehl.engines == (engine_bit(IclEngine::Rcs0) | engine_bit(IclEngine::Bcs0) | engine_bit(IclEngine::Vcs0) |
                                                engine_bit(IclEngine::Vecs0)));
  CHECK(icl.ppgtt_address_bits == 48 && ehl.ppgtt_address_bits == 36 && jsl.ppgtt_address_bits == 36);
  CHECK(icl.max_subslices == 8 && ehl.max_subslices == 4);
  CHECK(icl.max_cdclk_khz == 652800 && icl.max_cdclk_24mhz_khz == 648000);
  CHECK(ehl.max_cdclk_khz == 556800 && jsl.max_cdclk_24mhz_khz == 552000);
  CHECK(!icl.disable_repacking && ehl.disable_repacking && jsl.disable_repacking);
  CHECK(same(icl.guc_firmware, "i915/icl_guc_70.1.1.bin"));
  CHECK(same(ehl.huc_firmware, "i915/ehl_huc_9.0.0.bin"));
  CHECK(same(jsl.guc_firmware, "i915/ehl_guc_70.1.1.bin"));
  CHECK(same(icl.dmc_firmware, "i915/icl_dmc_ver1_09.bin") && icl.dmc_max_payload == 0x6000);
  CHECK(icl.mem_platform == intel_mem::Platform::IceLake && jsl.mem_platform == intel_mem::Platform::JasperLake);
  CHECK(icl.combo_ports == (port_bit(IclPort::A) | port_bit(IclPort::B)));
  CHECK(ehl.combo_ports == 0xF && ehl.ports == 0xF);
}

static void test_identify() {
  IclDevice d;
  CHECK(identify(0x8086, 0x8A52, 7, &d) == IdentifyResult::Ok);
  CHECK(d.valid() && d.platform() == IclPlatform::IceLake && d.stepping == Stepping::D0 && d.revision == 7);
  CHECK(d.mem.platform == intel_mem::Platform::IceLake && d.mem.graphics_version == 1100 && d.mem.revision == 7);
  CHECK(d.ports() == 0x3F);
  IclDevice no_f;
  CHECK(identify(0x8086, 0x8A51, 7, &no_f) == IdentifyResult::Ok && no_f.ports() == 0x1F);
  IclDevice untouched;
  CHECK(identify(0x8086, 0x8A52, 6, &untouched) == IdentifyResult::PreProduction && !untouched.valid());
  CHECK(identify(0x1002, 0x8A52, 7, &untouched) == IdentifyResult::NotGen11 && !untouched.valid());
  CHECK(identify(0x8086, 0x3E92, 0, &untouched) == IdentifyResult::NotGen11);
  IclDevice jsl;
  CHECK(identify(0x8086, 0x4E71, 1, &jsl) == IdentifyResult::Ok && jsl.stepping == Stepping::B0 && jsl.ports() == 0xF);
  CHECK(jsl.mem.platform == intel_mem::Platform::JasperLake);
}

static void test_matches() {
  const ArrayView<const driver::PciMatch> m = pci_matches();
  CHECK(m.size() == 26);
  PciDeviceInfo info{};
  info.vendor_id = 0x8086;
  info.class_code = 0x03;
  for (uint64_t i = 0; i < m.size(); ++i) {
    CHECK(m[i].vendor == 0x8086 && m[i].device == device_table()[i].device_id && m[i].device_mask == 0xFFFF && m[i].class_code == 0x03 &&
          m[i].subclass == 0xFF);
    info.device_id = device_table()[i].device_id;
    info.subclass = 0x00;
    CHECK(m[i].matches(info));
    info.subclass = 0x80;
    CHECK(m[i].matches(info));
  }
  info.device_id = 0x8A52;
  info.class_code = 0x04;   // not a display controller
  bool any = false;
  for (const driver::PciMatch& one : m) any |= one.matches(info);
  CHECK(!any);
}

// The companion's FW column against intel_mem's Gen11 range table (6.1), and a few generated values against section 5.
static void test_registers() {
  using namespace hardware::intel_icl::reg;
  CHECK(kRegisterTableCount == sizeof(kRegisterTable) / sizeof(kRegisterTable[0]) && kRegisterTableCount > 200);
  CHECK(kGen11GfxMstrIrq == 0x190010 && kGen6PcodeMailbox == 0x138124 && kGen8McrSelector == 0xFDC && kGen6RpStateCap == 0x145998);
  CHECK(gen11_gt_intr_dw(1) == 0x19001C && gen11_intr_identity_reg(1) == 0x190064 && gen11_iir_reg_selector(0) == 0x190070);
  CHECK(gen9_gfx_mocs(1) == 0xC804 && gen11_mfx2_mocs(0) == 0x10000 && gen9_lncfcmocs(31) == 0xB09C && gen10_pat_index(7) == 0x40FC);
  CHECK(forcewake_media_vdbox_gen11(2) == 0xA548 && forcewake_ack_media_vebox_gen11(0) == 0xD70);
  CHECK(ring::kTail == 0x30 && ring::kHead == 0x34 && ring::kStart == 0x38 && ring::kCtl == 0x3C && ring::kHwsPga == 0x80);
  CHECK(ring::kContextStatusPtr == 0x3A0 && ring::kExeclistSqContents == 0x510 && ring::kExeclistControl == 0x550);
  CHECK(ring::force_to_nonpriv(11) == 0x4FC && ring::gen8_ring_pdp_ldw(3) == 0x288 && ring::kResetCtl == 0xD0);
  CHECK(ring::kGen11VcsSfcLockStatus == 0x890 && ring::kGen11VecsSfcForcedLock == 0x201C);
  CHECK(field::kGen11RpmConfig0CrystalClockFreqMask.shift == 3 && field::kGen11RpmConfig0CrystalClockFreqMask.bits == 3);
  CHECK(genxml::kL3cntlreg == 0x7034 && genxml::kL3cntlreg_AllAllocation.shift == 25 && genxml::kL3cntlreg_AllAllocation.bits == 7);
  CHECK(genxml::kL3cntlreg_UrbAllocation.shift == 1 && genxml::kL3cntlreg_UrbAllocation.bits == 7);

  drivertest::IntelMemRig rig(intel_mem::Platform::IceLake);
  uint32_t compared = 0;
  for (const RegisterInfo& r : kRegisterTable) {
    if (r.offset >= 0x40000 && r.offset < 0x116000) {
      CHECK(r.domain == FwDomain::kNone);   // display and above: no well (6.1 table, 0x40000-0x1BFFFF)
      continue;
    }
    if (r.offset >= 0x116000) continue;      // outside intel_mem's lookup window: the companion says "-" for all of these
    const intel_mem::DomainMask d = rig.uncore.read_domains(r.offset);
    intel_mem::DomainMask want = 0;
    switch (r.domain) {
      case FwDomain::kNone: want = 0; break;
      case FwDomain::kRender: want = intel_mem::domain_bit(intel_mem::Domain::Render); break;
      case FwDomain::kGt: want = intel_mem::domain_bit(intel_mem::Domain::Gt); break;
      case FwDomain::kVd0: want = intel_mem::domain_bit(intel_mem::Domain::Vdbox0); break;
      case FwDomain::kVd2: want = intel_mem::domain_bit(intel_mem::Domain::Vdbox2); break;
      case FwDomain::kVe0: want = intel_mem::domain_bit(intel_mem::Domain::Vebox0); break;
      case FwDomain::kEngine: continue;   // "the engine's own": depends on which engine, checked per engine elsewhere
    }
    if (d != want) printf("  %s 0x%x: companion %u, intel_mem 0x%x\n", r.name, r.offset, static_cast<unsigned>(r.domain), d);
    CHECK(d == want);
    ++compared;
  }
  CHECK(compared > 150);
  for (const RegisterInfo& r : kRegisterTable) {
    if (r.offset >= 0x116000) CHECK(r.domain == FwDomain::kNone);
  }
}

// 9.2 against intel_mem's table for each platform, and the programming through the uncore.
static void test_pat() {
  for (IclPlatform p : {IclPlatform::IceLake, IclPlatform::ElkhartLake, IclPlatform::JasperLake}) {
    intel_mem::PatWrite writes[intel_mem::IntelMemPat::kMaxWrites];
    uint32_t count = 0;
    const intel_mem::IntelMemDevice device = intel_mem::make_device(platform_facts(p).mem_platform);
    CHECK(intel_mem::IntelMemPat::table(device, false, writes, &count) && count == 8);
    for (uint32_t i = 0; i < 8 && i < count; ++i) CHECK(writes[i].offset == kPrivatePatBase + 4 * i && writes[i].value == kPrivatePat[i]);
  }
  drivertest::IntelMemRig rig(intel_mem::Platform::IceLake);
  CHECK(intel_mem::IntelMemPat::program(rig.uncore, nullptr) == intel_mem::MemStatus::Ok);
  for (uint32_t i = 0; i < 8; ++i) CHECK(rig.gt.regs.peek(kPrivatePatBase + 4 * i) == kPrivatePat[i]);
}

int main() {
  test_pat();
  test_table();
  test_media_sysinfo();
  test_steppings();
  test_facts();
  test_identify();
  test_matches();
  test_registers();
  if (g_failed) {
    printf("IntelIclDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclDeviceTest: all passed\n");
  return 0;
}
