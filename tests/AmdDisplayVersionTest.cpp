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

// AMD display engine identification (DisplayCore.md 1.1, 1.2, 8.1) and register addressing (section 4) against the document's own
// examples, and the register map's refusals: a register, instance, field or segment a version does not have is never accessed.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using V = AmdDisplayVersion;
using F = AmdGpuFamily;

V by_family(F family, uint32_t rev, uint16_t device = 0x7300) { return amd_display_identify_by_family(uint16_t(family), uint8_t(rev), device).version; }

bool name_is(StringView name, const char* text) { return name.size() == strlen(text) && memcmp(name.data(), text, name.size()) == 0; }

void test_family_table() {
  CHECK(by_family(F::Si, 0x01) == V::Dce60);   // Tahiti
  CHECK(by_family(F::Si, 0x3B) == V::Dce60);   // Cape Verde
  CHECK(by_family(F::Si, 0x3C) == V::Dce64);   // Oland
  CHECK(by_family(F::Si, 0x45) == V::Dce64);
  CHECK(by_family(F::Si, 0x46) == V::Dce61);   // Hainan
  CHECK(by_family(F::Ci, 0x14) == V::Dce80);
  CHECK(by_family(F::Kv, 0x01) == V::Dce81);
  CHECK(by_family(F::Kv, 0x80) == V::Dce81);
  CHECK(by_family(F::Kv, 0x81) == V::Dce83);
  CHECK(by_family(F::Kv, 0xA1) == V::Dce83);
  CHECK(by_family(F::Cz, 0x61) == V::Dce110);
  CHECK(by_family(F::Vi, 19) == V::Unknown);   // Iceland/Topaz: no display engine
  CHECK(by_family(F::Vi, 20) == V::Dce100);
  CHECK(by_family(F::Vi, 60) == V::Dce100);
  CHECK(by_family(F::Vi, 79) == V::Dce100);
  CHECK(by_family(F::Vi, 80) == V::Dce112);
  CHECK(by_family(F::Vi, 109) == V::Dce112);
  CHECK(by_family(F::Vi, 110) == V::Dce1122);
  CHECK(by_family(F::Ai, 39) == V::Dce120);
  CHECK(by_family(F::Ai, 40) == V::Dce121);
  CHECK(by_family(F::Rv, 0x01) == V::Dcn10);
  CHECK(by_family(F::Rv, 0x41) == V::Dcn10);   // Picasso
  CHECK(by_family(F::Rv, 0x81) == V::Dcn101);
  CHECK(by_family(F::Rv, 0x90) == V::Dcn101);
  CHECK(by_family(F::Rv, 0x91) == V::Dcn21);
  CHECK(by_family(F::Rv, 0xFE) == V::Dcn21);
  CHECK(by_family(F::Rv, 0xFF) == V::Dcn10);
  CHECK(by_family(F::Nv, 0) == V::Dcn20);
  CHECK(by_family(F::Nv, 39) == V::Dcn20);
  CHECK(by_family(F::Nv, 40) == V::Dcn30);
  CHECK(by_family(F::Nv, 59) == V::Dcn30);
  CHECK(by_family(F::Nv, 60) == V::Dcn302);
  CHECK(by_family(F::Nv, 70) == V::Dcn303);
  for (uint16_t device : {uint16_t(0x13FE), uint16_t(0x143F), uint16_t(0x13F9), uint16_t(0x13FC), uint16_t(0x13DB)}) {
    CHECK(by_family(F::Nv, 0x82, device) == V::Dcn201);
  }
  CHECK(by_family(F::Nv, 0, 0x13FD) == V::Dcn20);
  CHECK(by_family(F::Vgh, 1) == V::Dcn301);
  CHECK(by_family(F::YellowCarp, 1) == V::Dcn31);
  CHECK(by_family(F::Gc1036, 1) == V::Dcn315);
  CHECK(by_family(F::Gc1037, 1) == V::Dcn316);
  CHECK(by_family(F::Gc1100, 0x0F) == V::Dcn32);
  CHECK(by_family(F::Gc1100, 0x10) == V::Dcn321);
  CHECK(by_family(F::Gc1100, 0x1F) == V::Dcn321);
  CHECK(by_family(F::Gc1100, 0x20) == V::Dcn32);   // Navi 32
  CHECK(by_family(F::Gc1101, 1) == V::Dcn314);
  CHECK(by_family(F::Gc1150, 0x01) == V::Dcn35);
  CHECK(by_family(F::Gc1150, 0x50) == V::Dcn36);
  CHECK(by_family(F::Gc1150, 0xBF) == V::Dcn36);
  CHECK(by_family(F::Gc1150, 0xC0) == V::Dcn351);
  CHECK(by_family(F::Gc1150, 0xCF) == V::Dcn351);
  CHECK(by_family(F::Gc1150, 0xD0) == V::Dcn421);
  CHECK(by_family(F::Gc1150, 0xE0) == V::Dcn35);
  CHECK(by_family(F::Gc1154, 1) == V::Dcn42);
  CHECK(by_family(F::Gc1200, 0x3F) == V::Unknown);
  CHECK(by_family(F::Gc1200, 0x40) == V::Dcn401);
  CHECK(by_family(F::Gc1200, 0x50) == V::Dcn401);
  CHECK(by_family(F::Gc1301, 1) == V::Dcn60);
  CHECK(amd_display_identify_by_family(999, 0, 0).version == V::Unknown);
}

void test_ip_table() {
  CHECK(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0).version == V::Dcn314);
  CHECK(amd_display_identify_by_ip(3, 1, 2, 0, 0, 0).version == V::Dcn31);
  CHECK(amd_display_identify_by_ip(3, 1, 3, 0, 0, 0).version == V::Dcn31);
  CHECK(amd_display_identify_by_ip(4, 1, 0, 0, 0, 0).version == V::Dcn401);
  CHECK(amd_display_identify_by_ip(2, 0, 3, 0, 0, 0).version == V::Dcn201);
  CHECK(amd_display_identify_by_ip(6, 0, 0, 0, 0, 0).version == V::Dcn60);
  CHECK(amd_display_identify_by_ip(3, 2, 2, 0, 0, 0).version == V::Unknown);   // not a listed DCE_HWIP version
  CHECK(amd_display_identify_by_ip(9, 9, 9, 0, 0, 0).version == V::Unknown);
  const AmdDisplayIdentity id = amd_display_identify_by_ip(3, 5, 1, uint16_t(F::Gc1150), 0xC1, 0x150E);
  CHECK(id.ip_major == 3 && id.ip_minor == 5 && id.ip_revision == 1 && id.internal_revision == 0xC1 && id.pci_device == 0x150E);
  CHECK(name_is(amd_display_version_name(V::Dcn351), "DCN 3.5.1"));
  CHECK(name_is(amd_display_version_name(V::Dce1122), "DCE 11.22"));
  CHECK(name_is(amd_display_version_name(V(200)), "unknown"));
  CHECK(amd_display_is_dcn(V::Dcn10) && !amd_display_is_dcn(V::Dce121) && !amd_display_is_dcn(V::Unknown) && !amd_display_is_dcn(V::Count));
  CHECK(amd_display_register_table(V::Dce61) == AmdDisplayRegisterTable::Dce60);
  CHECK(amd_display_register_table(V::Dcn101) == AmdDisplayRegisterTable::Dcn10);
  CHECK(amd_display_register_table(V::Dce121) == AmdDisplayRegisterTable::Dce120);
}

void test_resources() {
  AmdDisplayResources r;
  // Section 1.2 rows.
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Si), 0x3C, 0), &r) && r.otgs == 2 && r.pipes == 2);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Vi), 85, 0), &r) && r.otgs == 6 && r.plls == 8);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Vi), 95, 0), &r) && r.otgs == 5 && r.stream_encoders == 5);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Cz), 0x61, 0), &r) && r.otgs == 2);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Cz), 0x01, 0), &r) && r.otgs == 3);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Rv), 0x81, 0), &r) && r.otgs == 3 && r.pipes == 3);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Nv), 0, 0x7310), &r) && r.otgs == 6 && r.dscs == 6 && r.dwbs == 1);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Nv), 21, 0x7340), &r) && r.otgs == 5 && r.dscs == 5);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Nv), 0x82, 0x13FE), &r) && r.otgs == 2 && r.pipes == 4);
  CHECK(amd_display_resources(amd_display_identify_by_family(uint16_t(F::Rv), 0x91, 0), &r) && r.otgs == 4 && r.stream_encoders == 5 && r.dscs == 3);
  CHECK(amd_display_resources(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0), &r) && r.otgs == 4 && r.dscs == 4 && r.hpo_dp_stream == 4 && r.hpo_dp_link == 2);
  CHECK(amd_display_resources(amd_display_identify_by_ip(4, 1, 0, 0, 0, 0), &r) && r.stream_encoders == 4 && r.hpo_dp_link == 4);
  CHECK(amd_display_resources(amd_display_identify_by_ip(4, 2, 1, 0, 0, 0), &r) && r.otgs == 3 && r.stream_encoders == 3);
  // Display IP 2.0.3: never more than 2 CRTCs, HPD lines and DIGs.
  CHECK(amd_display_resources(amd_display_identify_by_ip(2, 0, 3, uint16_t(F::Nv), 0x82, 0x13FE), &r) && r.otgs == 2 && r.hpds <= 2 &&
        r.dig_link_encoders <= 2);
  CHECK(!amd_display_resources(AmdDisplayIdentity{}, &r));
  CHECK(!amd_display_resources(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0), nullptr));
}

void test_microcontroller_and_firmware() {
  auto fw = [](const AmdDisplayIdentity& id, const char* name) { return name_is(amd_display_firmware_name(id), name); };
  CHECK(amd_display_microcontroller(amd_display_identify_by_family(uint16_t(F::Rv), 0x01, 0)) == AmdDisplayMicrocontroller::Dmcu);
  CHECK(fw(amd_display_identify_by_family(uint16_t(F::Rv), 0x01, 0), "amdgpu/raven_dmcu.bin"));
  CHECK(fw(amd_display_identify_by_family(uint16_t(F::Nv), 12, 0x7360), "amdgpu/navi12_dmcu.bin"));
  CHECK(fw(amd_display_identify_by_family(uint16_t(F::Nv), 0, 0x731F), ""));
  CHECK(amd_display_microcontroller(amd_display_identify_by_family(uint16_t(F::Nv), 0, 0x731F)) == AmdDisplayMicrocontroller::None);
  CHECK(fw(amd_display_identify_by_family(uint16_t(F::Rv), 0x91, 0), "amdgpu/renoir_dmcub.bin"));
  CHECK(fw(amd_display_identify_by_family(uint16_t(F::Rv), 0xA1, 0), "amdgpu/green_sardine_dmcub.bin"));
  CHECK(fw(amd_display_identify_by_family(uint16_t(F::Nv), 0x29, 0x73BF), "amdgpu/sienna_cichlid_dmcub.bin"));
  CHECK(fw(amd_display_identify_by_family(uint16_t(F::Nv), 0x33, 0x73DF), "amdgpu/navy_flounder_dmcub.bin"));
  CHECK(fw(amd_display_identify_by_ip(3, 2, 1, 0, 0, 0), "amdgpu/dcn_3_2_1_dmcub.bin"));
  CHECK(fw(amd_display_identify_by_ip(3, 1, 3, 0, 0, 0), "amdgpu/yellow_carp_dmcub.bin"));
  CHECK(fw(amd_display_identify_by_ip(6, 0, 0, 0, 0, 0), "amdgpu/dcn_6_0_0_dmcub.bin"));
  CHECK(amd_display_microcontroller(amd_display_identify_by_ip(3, 5, 0, 0, 0, 0)) == AmdDisplayMicrocontroller::Dmcub);
  CHECK(amd_display_microcontroller(amd_display_identify_by_ip(2, 0, 3, 0, 0, 0)) == AmdDisplayMicrocontroller::None);
  CHECK(amd_display_microcontroller(amd_display_identify_by_family(uint16_t(F::Si), 1, 0)) == AmdDisplayMicrocontroller::None);
  CHECK(fw(AmdDisplayIdentity{}, ""));
}

void test_segments_and_offsets() {
  // Section 4: DCN 3.2 OTG0_OTG_H_TOTAL = SEG2 0x1B2A -> 0x13FA8; DMCUB_CNTL = SEG2 0x01F6 -> 0xDAD8.
  RegisterModel mmio("mmio", 0x100000);
  const AmdDisplayIdentity dcn32 = amd_display_identify_by_ip(3, 2, 0, 0, 0, 0);
  AmdDisplayRegisterMap map(mmio, amd_display_register_table(dcn32.version), amd_display_default_segments(dcn32));
  uint64_t at = 0;
  CHECK(map.offset(AmdDisplayReg::OtgHTotal, 0, &at) && at == 0x13FA8);
  CHECK(map.offset(AmdDisplayReg::DmcubCntl, 0, &at) && at == 0xDAD8);
  CHECK(map.instance_count(AmdDisplayReg::OtgHTotal) == 4);
  CHECK(!map.offset(AmdDisplayReg::OtgHTotal, 4, &at));   // DCN 3.2 has 4 OTGs
  // Section 8.1: DMCUB_GPINT_DATAIN1 at dword 0x34C0 + 0x01F8 (byte 0xDAE0) on DCN 4.0.1.
  const AmdDisplayIdentity dcn401 = amd_display_identify_by_ip(4, 1, 0, 0, 0, 0);
  AmdDisplayRegisterMap map401(mmio, amd_display_register_table(dcn401.version), amd_display_default_segments(dcn401));
  CHECK(map401.offset(AmdDisplayReg::DmcubGpintDatain, 1, &at) && at == 0xDAE0);
  CHECK(map401.offset(AmdDisplayReg::DmcubScratch, 17, &at));
  // Field read and update by name, through the generated field table.
  const driver::RegisterField enable = map.field(AmdDisplayField::DmcubCntl_DmcubEnable);
  CHECK(enable.bits == 1);
  CHECK(map.update_field(AmdDisplayField::DmcubCntl_DmcubEnable, 0, 1));
  CHECK(mmio.peek(0xDAD8) == enable.mask());
  uint32_t value = 0;
  CHECK(map.read_field(AmdDisplayField::DmcubCntl_DmcubEnable, 0, &value) && value == 1);
  // A field of another register is refused, and nothing is written.
  const AmdDisplayRegisterMap::FieldValue wrong{AmdDisplayField::OtgHTotal_OtgHTotal, 5};
  const size_t writes = mmio.writes().size();
  CHECK(!map.update(AmdDisplayReg::DmcubCntl, 0, &wrong, 1));
  CHECK(mmio.writes().size() == writes);
  uint32_t composed = 0;
  CHECK(!map.compose(AmdDisplayReg::DmcubCntl, &wrong, 1, &composed));
  // Register that the version lacks: DCN 2.0 has no DMCUB_CNTL2.
  const AmdDisplayIdentity dcn20 = amd_display_identify_by_family(uint16_t(F::Nv), 0, 0x731F);
  AmdDisplayRegisterMap map20(mmio, amd_display_register_table(dcn20.version), amd_display_default_segments(dcn20));
  CHECK(!map20.has(AmdDisplayReg::DmcubCntl2));
  CHECK(!map20.write(AmdDisplayReg::DmcubCntl2, 0, 1));
  CHECK(!map20.has_field(AmdDisplayField::DmcubCntl2_DmcubSoftReset));
  CHECK(map20.has_field(AmdDisplayField::DmcubCntl_DmcubSoftReset));
  CHECK(mmio.writes().size() == writes);
  // Out-of-range enums are refused, not indexed.
  CHECK(!map.offset(AmdDisplayReg(0xFFFF), 0, &at));
  CHECK(map.field(AmdDisplayField(0xFFFF)).bits == 0);
  CHECK(map.instance_count(AmdDisplayReg(0xFFFF)) == 0);
}

void test_segment_defaults() {
  const AmdDisplaySegmentBases vega = amd_display_default_segments(amd_display_identify_by_family(uint16_t(F::Ai), 1, 0));
  CHECK(vega.base[0] == 0x12 && vega.base[1] == 0xC0 && vega.base[2] == 0x34C0 && vega.base[3] == 0 && vega.base[4] == 0);
  const AmdDisplaySegmentBases navi10 = amd_display_default_segments(amd_display_identify_by_family(uint16_t(F::Nv), 1, 0x731F));
  CHECK(navi10.base[3] == 0x9000 && navi10.base[4] == 0);
  const AmdDisplaySegmentBases navi14 = amd_display_default_segments(amd_display_identify_by_family(uint16_t(F::Nv), 21, 0x7340));
  CHECK(navi14.base[4] == 0x02403C00);
  const AmdDisplaySegmentBases polaris = amd_display_default_segments(amd_display_identify_by_family(uint16_t(F::Vi), 85, 0));
  CHECK(polaris.base[2] == 0 && polaris.known[2]);
  // DCN 6.0: SEG3 is in no source; a SEG3 register is refused until IP discovery sets it.
  const AmdDisplayIdentity dcn60 = amd_display_identify_by_ip(6, 0, 0, 0, 0, 0);
  const AmdDisplaySegmentBases seg60 = amd_display_default_segments(dcn60);
  CHECK(!seg60.known[3] && seg60.known[2]);
  RegisterModel mmio("mmio", 0x100000);
  AmdDisplayRegisterMap map(mmio, amd_display_register_table(dcn60.version), seg60);
  uint64_t at = 0;
  CHECK(map.offset(AmdDisplayReg::DmcubCntl, 0, &at));
  CHECK(!map.offset(AmdDisplayReg::MpccTopSel, 0, &at));   // MPC is SEG3
  map.set_segment(3, 0x9000);
  CHECK(map.offset(AmdDisplayReg::MpccTopSel, 0, &at));
  map.set_segment(9, 1);   // out of range: ignored
  // DCE 11.2 absolute addresses: a DCN-only register is simply absent.
  AmdDisplayRegisterMap dce(mmio, AmdDisplayRegisterTable::Dce112, polaris);
  CHECK(!dce.has(AmdDisplayReg::DmcubCntl));
}

void test_poll_field() {
  RegisterModel mmio("mmio", 0x100000);
  FakeDriverTime time;
  const AmdDisplayIdentity id = amd_display_identify_by_ip(3, 1, 4, 0, 0, 0);
  AmdDisplayRegisterMap map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id));
  uint64_t at = 0;
  CHECK(map.offset(AmdDisplayReg::DmcubCntl, 0, &at));
  const driver::RegisterField pwait = map.field(AmdDisplayField::DmcubCntl_DmcubPwaitModeStatus);
  CHECK(pwait.bits != 0);
  mmio.define(at).script({0, 0, pwait.mask()});
  uint32_t last = 0;
  CHECK(map.poll_field(AmdDisplayField::DmcubCntl_DmcubPwaitModeStatus, 0, 1, time, 1000, 1, &last) && last == 1);
  mmio.poke(at, 0);
  CHECK(!map.poll_field(AmdDisplayField::DmcubCntl_DmcubPwaitModeStatus, 0, 1, time, 50, 1, &last) && last == 0);
  CHECK(!map.poll_field(AmdDisplayField::OtgHTotal_OtgHTotal, 9, 1, time, 50, 1));
}

}  // namespace

int main() {
  test_family_table();
  test_ip_table();
  test_resources();
  test_microcontroller_and_firmware();
  test_segments_and_offsets();
  test_segment_defaults();
  test_poll_field();
  if (g_failed != 0) {
    printf("AmdDisplayVersionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayVersionTest: all passed\n");
  return 0;
}
