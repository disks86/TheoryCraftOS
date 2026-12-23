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

// The display side of audio (DisplayCore.md 12.11): the generated N/CTS tables against rows of DisplayCore.Tables.md section 6, the
// rule for unlisted clocks and 30 bpp, the refusals; the ACR registers, the endpoint routing (DIG_AFMT on DCE to DCN 2.1, AFMT{n} with
// its instance in SEG3 from DCN 3.0) and the audio DTO source on DCE 11.2, DCN 1.0 and DCN 3.1, with the parts that lack them.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAudio.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity polaris() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 80, 0x67DF); }
AmdDisplayIdentity raven() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Rv), 1, 0x15DD); }

struct Rig {
  RegisterModel mmio{"dc", 0x1000000};
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  AmdDisplayAudio audio;
  explicit Rig(AmdDisplayIdentity id)
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), audio(map, id) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t get(Fd f, uint32_t instance = 0) const {
    return map.field(f).take(uint32_t(mmio.peek(at(kAmdDisplayFieldRegister[uint32_t(f)], instance))));
  }
};

bool same(const AmdHdmiAcrValues& v, uint32_t n32, uint32_t cts32, uint32_t n44, uint32_t cts44, uint32_t n48, uint32_t cts48) {
  return v.n32 == n32 && v.cts32 == cts32 && v.n44 == n44 && v.cts44 == cts44 && v.n48 == n48 && v.cts48 == cts48;
}

void test_tables() {
  CHECK(kAmdAcrTable24Count == 16 && kAmdAcrTable36Count == 14 && kAmdAcrTable48Count == 14);
  const ArrayView<const AmdHdmiAcrRow> tables[] = {ArrayView<const AmdHdmiAcrRow>(kAmdAcrTable24, kAmdAcrTable24Count),
                                                   ArrayView<const AmdHdmiAcrRow>(kAmdAcrTable36, kAmdAcrTable36Count),
                                                   ArrayView<const AmdHdmiAcrRow>(kAmdAcrTable48, kAmdAcrTable48Count)};
  const uint32_t depths[] = {24, 36, 48};
  for (uint32_t t = 0; t < 3; ++t) {
    uint32_t previous = 0;
    for (const AmdHdmiAcrRow& row : tables[t]) {
      CHECK(row.pixel_clock_10khz > previous);   // ascending, for the search
      previous = row.pixel_clock_10khz;
      AmdHdmiAcrValues v;
      CHECK(amd_hdmi_acr_values(row.pixel_clock_10khz, depths[t], &v) == S::Ok);
      CHECK(same(v, row.values.n32, row.values.cts32, row.values.n44, row.values.cts44, row.values.n48, row.values.cts48));
    }
  }
  AmdHdmiAcrValues v;
  CHECK(amd_hdmi_acr_values(7425, 24, &v) == S::Ok && same(v, 4096, 74250, 6272, 82500, 6144, 74250));
  CHECK(amd_hdmi_acr_values(7417, 24, &v) == S::Ok && same(v, 11648, 210937, 17836, 234375, 11648, 140625));
  CHECK(amd_hdmi_acr_values(59400, 24, &v) == S::Ok && same(v, 3072, 445500, 9408, 990000, 6144, 594000));
  CHECK(amd_hdmi_acr_values(2517, 36, &v) == S::Ok && same(v, 9152, 84375, 7007, 48875, 9152, 56250));
  CHECK(amd_hdmi_acr_values(29700, 36, &v) == S::Ok && same(v, 4096, 445500, 4704, 371250, 5120, 371250));
  CHECK(amd_hdmi_acr_values(2702, 48, &v) == S::Ok && same(v, 4096, 54054, 6267, 60060, 8192, 54054));   // the 6267 of the table
  // 59400 is in the 24 bpp table only: 36 bpp falls back to the rule.
  CHECK(amd_hdmi_acr_values(59400, 36, &v) == S::Ok && same(v, 4096, 594000, 6272, 594000, 6144, 594000));
  // Unlisted clocks and 30 bpp: N 4096/6272/6144, CTS = the pixel clock in kHz.
  CHECK(amd_hdmi_acr_values(10000, 24, &v) == S::Ok && same(v, 4096, 100000, 6272, 100000, 6144, 100000));
  CHECK(amd_hdmi_acr_values(7425, 30, &v) == S::Ok && same(v, 4096, 74250, 6272, 74250, 6144, 74250));
  CHECK(amd_hdmi_acr_values(104857, 24, &v) == S::Ok && v.cts32 == 1048570);
  // Refusals leave the output alone.
  AmdHdmiAcrValues untouched;
  untouched.n32 = 77;
  CHECK(amd_hdmi_acr_values(104858, 24, &untouched) == S::BadArgument && untouched.n32 == 77);   // CTS beyond 20 bits
  CHECK(amd_hdmi_acr_values(0, 24, &untouched) == S::BadArgument && untouched.n32 == 77);
  CHECK(amd_hdmi_acr_values(7425, 32, &untouched) == S::BadArgument && amd_hdmi_acr_values(7425, 16, &untouched) == S::BadArgument);
  CHECK(untouched.n32 == 77);
}

void test_acr_registers() {
  Rig rig(raven());
  const uint64_t seg2 = rig.map.segments().base[2];
  CHECK(rig.at(R::HdmiAcr320, 2) == (seg2 + 0x2096 + 0x200) * 4 && rig.at(R::HdmiAcr481, 2) == (seg2 + 0x209B + 0x200) * 4);
  CHECK(rig.at(R::HdmiAcrPacketControl, 2) == (seg2 + 0x2074 + 0x200) * 4);
  rig.mmio.poke(rig.at(R::HdmiAcrPacketControl, 2), 0x80000101);   // priority 1, source 1, send 1
  AmdHdmiAcrValues v;
  CHECK(amd_hdmi_acr_values(14835, 24, &v) == S::Ok);
  CHECK(rig.audio.program_hdmi_acr(2, v) == S::Ok);
  CHECK(rig.mmio.peek(rig.at(R::HdmiAcr320, 2)) == (421875u << 12) && rig.mmio.peek(rig.at(R::HdmiAcr321, 2)) == 11648);
  CHECK(rig.mmio.peek(rig.at(R::HdmiAcr440, 2)) == (234375u << 12) && rig.mmio.peek(rig.at(R::HdmiAcr441, 2)) == 8918);
  CHECK(rig.mmio.peek(rig.at(R::HdmiAcr480, 2)) == (140625u << 12) && rig.mmio.peek(rig.at(R::HdmiAcr481, 2)) == 5824);
  CHECK(rig.get(Fd::HdmiAcrPacketControl_HdmiAcrAutoSend, 2) == 1 && rig.get(Fd::HdmiAcrPacketControl_HdmiAcrSource, 2) == 0);
  CHECK(rig.get(Fd::HdmiAcrPacketControl_HdmiAcrAudioPriority, 2) == 0 && rig.get(Fd::HdmiAcrPacketControl_HdmiAcrSend, 2) == 1);
  CHECK(rig.mmio.peek(rig.at(R::HdmiAcr321, 1)) == 0);   // other encoders untouched
  CHECK(rig.audio.program_hdmi_acr(2, v, false) == S::Ok && rig.get(Fd::HdmiAcrPacketControl_HdmiAcrSource, 2) == 1);
  // A value beyond 20 bits, or an encoder the part lacks: nothing written.
  const uint64_t writes = rig.mmio.write_count();
  AmdHdmiAcrValues big = v;
  big.cts44 = 1u << 20;
  CHECK(rig.audio.program_hdmi_acr(2, big) == S::BadArgument);
  CHECK(rig.audio.program_hdmi_acr(7, v) == S::MissingRegister);
  CHECK(rig.mmio.write_count() == writes);

  Rig dce(polaris());
  CHECK(dce.audio.program_hdmi_acr(0, v) == S::Ok && dce.get(Fd::HdmiAcr321_HdmiAcrN32, 0) == 11648);
}

void test_routing() {
  Rig rig(raven());
  const uint64_t seg2 = rig.map.segments().base[2];
  CHECK(rig.at(R::AfmtAudioSrcControl, 3) == (seg2 + 0x20AD + 0x300) * 4);
  CHECK(rig.audio.route_endpoint(3, 5) == S::Ok && rig.get(Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, 3) == 5);
  CHECK(rig.audio.route_endpoint(3, 8) == S::BadArgument && rig.get(Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, 3) == 5);
  CHECK(rig.audio.route_endpoint(7, 1) == S::MissingRegister);
  // DCN 3.1: the AFMT block; instance 5 lives in SEG3.
  Rig yc(ip(3, 1, 4));
  CHECK(yc.at(R::AfmtAudioSrcControl, 1) == (yc.map.segments().base[2] + 0x2185) * 4);
  CHECK(yc.at(R::AfmtAudioSrcControl, 5) == (yc.map.segments().base[3] + 0x092D) * 4);
  CHECK(yc.audio.route_endpoint(5, 6) == S::Ok && yc.get(Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, 5) == 6);
  // DCN 4.2 lists no AFMT audio source.
  Rig dcn42(ip(4, 2, 0));
  CHECK(dcn42.audio.route_endpoint(0, 0) == S::MissingRegister);
}

void test_dto_source() {
  Rig rig(raven());
  CHECK(rig.audio.select_dto(2, AmdAudioDtoRoute::DisplayPort) == S::Ok);
  CHECK(rig.get(Fd::DccgAudioDtoSource_DccgAudioDto0SourceSel) == 2 && rig.get(Fd::DccgAudioDtoSource_DccgAudioDtoSel) == 1);
  CHECK(rig.audio.select_dto(1, AmdAudioDtoRoute::Hdmi) == S::Ok);
  CHECK(rig.get(Fd::DccgAudioDtoSource_DccgAudioDto0SourceSel) == 1 && rig.get(Fd::DccgAudioDtoSource_DccgAudioDtoSel) == 0);
  CHECK(rig.audio.select_dto(1, AmdAudioDtoRoute::Dtbclk) == S::BadArgument && rig.audio.select_dto(1, AmdAudioDtoRoute::None) == S::BadArgument);
  CHECK(rig.audio.select_dto(8, AmdAudioDtoRoute::Hdmi) == S::BadArgument && rig.get(Fd::DccgAudioDtoSource_DccgAudioDto0SourceSel) == 1);
  CHECK(rig.audio.select_dto(0, AmdAudioDtoRoute(2)) == S::BadArgument);
  Rig yc(ip(3, 1, 4));
  CHECK(yc.audio.select_dto(3, AmdAudioDtoRoute::Dtbclk) == S::Ok && yc.get(Fd::DccgAudioDtoSource_DccgAudioDtoSel) == 4);
  CHECK(yc.audio.select_dto(3, AmdAudioDtoRoute::None) == S::Ok && yc.get(Fd::DccgAudioDtoSource_DccgAudioDtoSel) == 3);
  Rig dce(polaris());
  CHECK(dce.audio.select_dto(0, AmdAudioDtoRoute::Hdmi) == S::Ok && dce.get(Fd::DccgAudioDtoSource_DccgAudioDtoSel) == 0);
}

}  // namespace

int main() {
  test_tables();
  test_acr_registers();
  test_routing();
  test_dto_source();
  if (g_failed != 0) {
    printf("AmdDisplayAudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayAudioTest: all passed\n");
  return 0;
}
