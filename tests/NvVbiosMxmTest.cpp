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

// NvVbiosMxm: the SOR and DDC maps with the built-in maps, the SIS parse (every descriptor size, checksum, versions, truncation and bit
// flips), the three SIS sources through a fake platform, and the DCB sanitising (docs/Hardware/Nvidia/VideoBios.md section 6, "MXM").
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMxm.hpp"

using namespace hardware::nv_vbios;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr size_t kSorMap = 0x900, kDdcMap = 0x940, kDcb = 0x400;

NvVbiosMxmInfo mxm_info(bool maps) {
  NvVbiosMxmInfo m;
  m.version = 0x30;
  if (maps) {
    m.sor_map = {true, kSorMap};
    m.ddc_map = {true, kDdcMap};
  }
  return m;
}

VbiosBuilder map_rom() {
  VbiosBuilder b(0x2000);
  b.image(0, 16, kImageTypePcAt, true);
  b.bytes(kSorMap, {0x10, 4, 0, 3, 0x00, 0x12, 0x24});
  b.bytes(kDdcMap, {0x10, 4, 0, 2, 0x21, 0x43});
  return b;
}

NvVbiosRom open_rom(const VbiosBuilder& b) {
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  return rom;
}

void test_maps() {
  VbiosBuilder b = map_rom();
  NvVbiosRom rom = open_rom(b);
  uint8_t v = 0xaa;
  const NvVbiosMxmInfo m = mxm_info(true);
  CHECK(mxm_sor_map(rom, m, 0x94, 2, &v) == NvVbiosTableStatus::Ok && v == 0x24);
  CHECK(mxm_sor_map(rom, m, 0x94, 3, &v) == NvVbiosTableStatus::Ok && v == 0x00);   // beyond the count
  CHECK(mxm_ddc_map(rom, m, 1, &v) == NvVbiosTableStatus::Ok && v == 0x43);
  CHECK(mxm_ddc_map(rom, m, 2, &v) == NvVbiosTableStatus::Ok && v == 0x00);
  // No tables: the built-in SOR maps and the MXM 2.x DDC default.
  const NvVbiosMxmInfo none = mxm_info(false);
  CHECK(mxm_sor_map(rom, none, 0x84, 1, &v) == NvVbiosTableStatus::Ok && v == 0x12);
  CHECK(mxm_sor_map(rom, none, 0x86, 8, &v) == NvVbiosTableStatus::Ok && v == 0x00);
  CHECK(mxm_sor_map(rom, none, 0x92, 9, &v) == NvVbiosTableStatus::Ok && v == 0x31);
  CHECK(mxm_sor_map(rom, none, 0x96, 10, &v) == NvVbiosTableStatus::Ok && v == 0x12);
  CHECK(mxm_sor_map(rom, none, 0x98, 4, &v) == NvVbiosTableStatus::Ok && v == 0x00);
  CHECK(mxm_sor_map(rom, none, 0x98, 2, &v) == NvVbiosTableStatus::Ok && v == 0x12);
  CHECK(mxm_sor_map(rom, none, 0x50, 1, &v) == NvVbiosTableStatus::Absent && v == 0);
  CHECK(mxm_ddc_map(rom, none, 5, &v) == NvVbiosTableStatus::Ok && v == 0x55);
  // Unknown table versions fall back too.
  b.u8(kSorMap, 0x20);
  b.u8(kDdcMap, 0x11);
  NvVbiosRom r2 = open_rom(b);
  CHECK(mxm_sor_map(r2, m, 0x94, 1, &v) == NvVbiosTableStatus::Ok && v == 0x14);
  CHECK(mxm_sor_map(r2, m, 0xa0, 1, &v) == NvVbiosTableStatus::UnknownVersion);
  CHECK(mxm_ddc_map(r2, m, 3, &v) == NvVbiosTableStatus::Ok && v == 0x33);
  // A pointer past the image.
  NvVbiosMxmInfo far = m;
  far.sor_map = {true, 0x3000};
  CHECK(mxm_sor_map(rom, far, 0x94, 1, &v) == NvVbiosTableStatus::Truncated);
}

// An SIS 3.0 with three output devices and one descriptor of every other type.
std::vector<uint8_t> make_sis(uint16_t version = 0x0300) {
  std::vector<uint8_t> s = {'M', 'X', 'M', '_', static_cast<uint8_t>(version >> 8), static_cast<uint8_t>(version), 0, 0};
  const bool v3 = version >= 0x0300;
  auto device = [&](uint32_t type, uint32_t ddc, uint32_t connector, uint32_t digital) {
    const uint32_t d = type << 4 | ddc << 8 | connector << 12 | digital << 19;
    s.push_back(static_cast<uint8_t>(d));
    s.push_back(static_cast<uint8_t>(d >> 8));
    s.push_back(static_cast<uint8_t>(d >> 16));
    for (int i = 3; i < (v3 ? 8 : 6); ++i) s.push_back(0);
  };
  device(2, 1, 0x03, 1);   // TMDS, DDC port 1, DVI-D, digital connection 1
  device(6, 0, 0x06, 2);   // DP, DDC port 0, DP connector, digital connection 2
  device(0, 0, 0x00, 0);   // CRT
  s.insert(s.end(), {0x01, 0, 0, 0});                                   // cooling
  s.insert(s.end(), {0x02, 0, 0, 0});                                   // thermal
  s.insert(s.end(), {0x03, 0, 0, 0});                                   // input power
  s.insert(s.end(), {0x04, 0, 0x20, 0, 1, 2, 3, 4});                    // GPIO: 2 records of 2 bytes (bits 24:20 = 2)
  s.insert(s.end(), {0x05, 0, 0, 0, 0, 0, 0, 0});                       // vendor
  if (v3) {
    s.insert(s.end(), {0x06, 0x10, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8});     // backlight: 1 record of 8
  } else {
    s.insert(s.end(), {0x06, 0, 0, 0, 0, 0, 0, 0});
  }
  s.insert(s.end(), {0x07, 0x01, 0, 0, 0, 0, 0, 0, 9, 9, 9, 9});       // fan: 1 record of 4
  s.push_back(0);                                                       // checksum byte
  const uint32_t length = static_cast<uint32_t>(s.size() - 8);
  s[6] = static_cast<uint8_t>(length);
  s[7] = static_cast<uint8_t>(length >> 8);
  uint8_t sum = 0;
  for (uint8_t c : s) sum = static_cast<uint8_t>(sum + c);
  s.back() = static_cast<uint8_t>(0x100 - sum);
  return s;
}

void fix_sum(std::vector<uint8_t>& s) {
  s.back() = 0;
  uint8_t sum = 0;
  for (uint8_t c : s) sum = static_cast<uint8_t>(sum + c);
  s.back() = static_cast<uint8_t>(0x100 - sum);
}

void test_sis() {
  std::vector<uint8_t> s = make_sis();
  NvVbiosMxmSis sis;
  CHECK(sis.parse(ConstByteView(s.data(), s.size())) == NvVbiosSisStatus::Ok);
  CHECK(sis.version() == 0x0300 && sis.output_device_count() == 3 && sis.descriptor_count() == 10);
  const NvVbiosMxmOutputDevice* d = sis.output_device(0);
  CHECK(d->type == 2 && d->ddc_port == 1 && d->connector_type == 3 && d->digital_connection == 1 && d->at == 8);
  CHECK(sis.output_device(1)->type == 6 && sis.output_device(1)->digital_connection == 2 && sis.output_device(3) == nullptr);
  std::vector<uint8_t> s2 = make_sis(0x0201);
  CHECK(sis.parse(ConstByteView(s2.data(), s2.size())) == NvVbiosSisStatus::Ok && sis.version() == 0x0201);
  CHECK(sis.output_device(1)->at == 14);   // 6-byte output devices before 3.0
  // Errors.
  std::vector<uint8_t> bad = s;
  bad[0] = 'N';
  CHECK(sis.parse(ConstByteView(bad.data(), bad.size())) == NvVbiosSisStatus::BadSignature);
  bad = s;
  bad[5] = 0x02;
  CHECK(sis.parse(ConstByteView(bad.data(), bad.size())) == NvVbiosSisStatus::BadVersion);
  bad = s;
  bad[20] ^= 1;
  CHECK(sis.parse(ConstByteView(bad.data(), bad.size())) == NvVbiosSisStatus::BadChecksum);
  bad = s;
  bad[8 + 24] = 0x09;   // the cooling descriptor becomes type 9
  fix_sum(bad);
  CHECK(sis.parse(ConstByteView(bad.data(), bad.size())) == NvVbiosSisStatus::UnknownDescriptor);
  bad = s;
  bad[8 + 24 + 12 + 2] = 0xf0;   // the GPIO descriptor claims 15 records
  fix_sum(bad);
  CHECK(sis.parse(ConstByteView(bad.data(), bad.size())) == NvVbiosSisStatus::Truncated);
  CHECK(sis.parse(ConstByteView(s.data(), 7)) == NvVbiosSisStatus::Truncated);
  // Every truncation and bit flip: never reads outside the view.
  for (size_t length = 0; length < s.size(); ++length) {
    CHECK(sis.parse(ConstByteView(s.data(), length)) != NvVbiosSisStatus::Ok);
  }
  std::vector<uint8_t> copy = s;
  for (size_t at = 0; at < s.size(); ++at) {
    for (int bit = 0; bit < 8; ++bit) {
      copy[at] = static_cast<uint8_t>(s[at] ^ (1u << bit));
      const NvVbiosSisStatus st = sis.parse(ConstByteView(copy.data(), copy.size()));
      if (at >= 8) CHECK(st != NvVbiosSisStatus::Ok || at == 6 || at == 7);   // any flip of the body breaks the checksum
      fix_sum(copy);
      (void)sis.parse(ConstByteView(copy.data(), copy.size()));
      copy = s;
    }
  }
}

class FakePlatform final : public NvVbiosMxmPlatform {
 public:
  bool eeprom_read(uint8_t bus, uint8_t address7, uint8_t offset, ByteView out) override {
    eeprom_calls.push_back(address7);
    last_bus = bus;
    const std::vector<uint8_t>* data = address7 == 0x54 ? &eeprom54 : (address7 == 0x56 ? &eeprom56 : nullptr);
    if (data == nullptr || data->empty() || offset + out.size() > data->size()) return false;
    memcpy(out.data(), data->data() + offset, out.size());
    return true;
  }
  bool acpi_dsm_mxms(uint32_t revision, ByteView out, uint32_t* length) override {
    dsm_revision = revision;
    if (dsm.empty() || dsm.size() > out.size()) return false;
    memcpy(out.data(), dsm.data(), dsm.size());
    *length = static_cast<uint32_t>(dsm.size());
    return true;
  }
  bool wmi_mxmi(uint8_t version, uint8_t* out_version) override {
    wmi_asked = version;
    *out_version = 0x30;
    return wmi_available;
  }
  bool wmi_mxms(uint8_t version, ByteView out, uint32_t* length) override {
    wmi_version = version;
    if (wmi.size() > out.size()) return false;
    memcpy(out.data(), wmi.data(), wmi.size());
    *length = static_cast<uint32_t>(wmi.size());
    return true;
  }
  std::vector<uint8_t> eeprom54, eeprom56, dsm, wmi;
  std::vector<uint8_t> eeprom_calls;
  uint8_t last_bus = 0xff, wmi_asked = 0, wmi_version = 0;
  uint32_t dsm_revision = 0;
  bool wmi_available = false;
};

void test_fetch() {
  VbiosBuilder b = map_rom();
  NvVbiosRom rom = open_rom(b);
  const NvVbiosMxmInfo m = mxm_info(true);
  std::vector<uint8_t> buffer(512);
  NvVbiosMxmSis sis;
  ConstByteView got;
  {
    FakePlatform p;
    p.eeprom56 = make_sis();
    CHECK(fetch_mxm_sis(rom, m, p, ByteView(buffer.data(), buffer.size()), &sis, &got) == NvVbiosSisSource::Eeprom);
    CHECK(p.last_bus == 3 && got.size() == p.eeprom56.size() && sis.output_device_count() == 3);
    CHECK(p.eeprom_calls.size() == 3 && p.eeprom_calls[0] == 0x54 && p.eeprom_calls[1] == 0x56);
  }
  {
    // A bad EEPROM image, then ACPI with the exact revision.
    FakePlatform p;
    p.eeprom54 = make_sis();
    p.eeprom54[20] ^= 0x40;
    p.dsm = make_sis();
    CHECK(fetch_mxm_sis(rom, m, p, ByteView(buffer.data(), buffer.size()), &sis, &got) == NvVbiosSisSource::AcpiDsm);
    CHECK(p.dsm_revision == 0x300);
  }
  {
    FakePlatform p;
    p.dsm = {1, 2, 3};
    p.wmi = make_sis(0x0200);
    p.wmi_available = true;
    CHECK(fetch_mxm_sis(rom, m, p, ByteView(buffer.data(), buffer.size()), &sis, &got) == NvVbiosSisSource::Wmi);
    CHECK(p.wmi_asked == 0x30 && p.wmi_version == 0x30 && sis.version() == 0x0200);
  }
  {
    FakePlatform p;
    p.eeprom54 = make_sis();
    CHECK(fetch_mxm_sis(rom, m, p, ByteView(buffer.data(), 16), &sis, &got) == NvVbiosSisSource::None);   // does not fit
    CHECK(got.empty() && sis.output_device_count() == 0);
    // No DDC map bus (0xf): no EEPROM read.
    b.u8(kDdcMap + 5, 0x4f);
    NvVbiosRom r2 = open_rom(b);
    FakePlatform q;
    q.eeprom54 = make_sis();
    CHECK(fetch_mxm_sis(r2, m, q, ByteView(buffer.data(), buffer.size()), &sis, &got) == NvVbiosSisSource::None);
    CHECK(q.eeprom_calls.empty());
  }
}

// A DCB 4.0: CRT, TMDS (OR 2, link 1), DP (OR 4, link 2), TMDS (OR 4, link 2, the DP connector's TMDS), LVDS (not in the SIS).
VbiosBuilder sanitise_rom() {
  VbiosBuilder b = map_rom();
  b.u16(0x36, kDcb);
  b.bytes(kDcb, {0x40, 0x10, 6, 8});
  b.u32(kDcb + 6, kDcbSignature);
  const size_t e = kDcb + 0x10;
  b.u32(e + 0x00, 0x010003f0);
  b.u32(e + 0x08, 0x02001302);
  b.u32(e + 0x0c, 0x00000010);
  b.u32(e + 0x10, 0x04002306);
  b.u32(e + 0x14, 0x00000020);
  b.u32(e + 0x18, 0x04002302);
  b.u32(e + 0x1c, 0x00000030);
  b.u32(e + 0x20, 0x01003303);
  b.u32(e + 0x28, 0x0000000e);
  return b;
}

void test_sanitise() {
  VbiosBuilder b = sanitise_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosDcb dcb;
  CHECK(dcb.open(rom, 0x94, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok && dcb.output_count() == 5);
  std::vector<uint8_t> bytes = make_sis();
  NvVbiosMxmSis sis;
  CHECK(sis.parse(ConstByteView(bytes.data(), bytes.size())) == NvVbiosSisStatus::Ok);
  NvVbiosMxmSanitiseResult r;
  CHECK(sanitise_dcb_with_mxm(rom, mxm_info(true), 0x94, sis, &dcb, &r) == NvVbiosTableStatus::Ok);
  CHECK(r.matched == 4 && r.disabled == 1 && r.unmatched_devices == 0);
  CHECK(dcb.output(0)->type == kDcbOutputAnalog && dcb.output(0)->i2c_index == 1);    // DDC port 0 -> 0x21, low nibble
  CHECK(dcb.output(1)->i2c_index == 3 && dcb.output(1)->link == 1);                   // DDC port 1 -> 0x43, SOR map 0x12
  CHECK(dcb.output(2)->type == kDcbOutputDp && dcb.output(2)->i2c_index == 2 && dcb.output(2)->link == 2);   // high nibble for DP
  CHECK(dcb.output(3)->type == kDcbOutputTmds && dcb.output(3)->i2c_index == 1);      // the DP device stood for it as TMDS
  CHECK(dcb.output(4)->type == kDcbOutputUnused);
  CHECK(r.connectors[1].set && r.connectors[1].type == kConnectorDviD && !r.connectors[2].set && !r.connectors[0].set);

  // An SIS 2.x changes no connector type; a DCB 3.0 is refused.
  std::vector<uint8_t> v2 = make_sis(0x0201);
  CHECK(sis.parse(ConstByteView(v2.data(), v2.size())) == NvVbiosSisStatus::Ok);
  CHECK(dcb.open(rom, 0x94, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
  CHECK(sanitise_dcb_with_mxm(rom, mxm_info(true), 0x94, sis, &dcb, &r) == NvVbiosTableStatus::Ok && !r.connectors[1].set);
  b.u8(kDcb, 0x30);
  NvVbiosRom r30 = open_rom(b);
  CHECK(dcb.open(r30, 0x94, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
  CHECK(sanitise_dcb_with_mxm(r30, mxm_info(true), 0x94, sis, &dcb, &r) == NvVbiosTableStatus::UnknownVersion);

  // A TMDS device listed in the SIS for digital connection 2: the DP device no longer stands for the TMDS output, which then takes the
  // TMDS device; and an LVDS connector type sets the power-script bit, eDP the bits 2 and 16.
  b.u8(kDcb, 0x40);
  NvVbiosRom r40 = open_rom(b);
  std::vector<uint8_t> s = {'M', 'X', 'M', '_', 3, 0, 0, 0};
  auto device = [&](uint32_t type, uint32_t ddc, uint32_t connector, uint32_t digital) {
    const uint32_t d = type << 4 | ddc << 8 | connector << 12 | digital << 19;
    s.insert(s.end(), {static_cast<uint8_t>(d), static_cast<uint8_t>(d >> 8), static_cast<uint8_t>(d >> 16), 0, 0, 0, 0, 0});
  };
  device(6, 0, 0x0e, 2);   // eDP
  device(2, 1, 0x02, 2);   // HDMI on the same digital connection
  device(3, 0, 0x01, 1);   // LVDS: SOR map 0x12 does not match OR 1 of the DCB's LVDS -> unmatched
  s.push_back(0);
  s[6] = static_cast<uint8_t>(s.size() - 8);
  fix_sum(s);
  CHECK(sis.parse(ConstByteView(s.data(), s.size())) == NvVbiosSisStatus::Ok);
  CHECK(dcb.open(r40, 0x94, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
  CHECK(sanitise_dcb_with_mxm(r40, mxm_info(true), 0x94, sis, &dcb, &r) == NvVbiosTableStatus::Ok);
  CHECK(r.matched == 2 && r.disabled == 3 && r.unmatched_devices == 1);
  CHECK(dcb.output(2)->type == kDcbOutputDp && (dcb.output(2)->conf & 0x00010004) == 0x00010004 && dcb.output(2)->lvds_power_scripts == false);
  CHECK(dcb.output(2)->dfp_power_control == 1);
  CHECK(dcb.output(3)->type == kDcbOutputTmds && dcb.output(3)->i2c_index == 3);
  CHECK(r.connectors[2].set && r.connectors[2].type == kConnectorHdmiA);   // the HDMI device was last to set connector 2
}

}  // namespace

int main() {
  test_maps();
  test_sis();
  test_fetch();
  test_sanitise();
  if (g_failed) {
    printf("NvVbiosMxmTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosMxmTest: all passed\n");
  return 0;
}
