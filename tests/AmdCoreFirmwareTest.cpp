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

// Host test of the amdgpu core's firmware rules (AmdgpuCore.md 8, 8.1; FirmwarePspSmu.md 8.2, 8.3): the signing variant and its suffix,
// the GPU-info and MES file names, the load method, the MES version word and its read through GRBM select, and the MES image parser
// with truncated, bit-flipped and lying images.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdCoreDevice.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(const FirmwareName& name, const char* text) { return name.equals(StringView(text)); }

void test_variants() {
  const IpVersion mp0_15_0_0{15, 0, 0}, mp0_15_0_9{15, 0, 9}, mp0_13{13, 0, 4};
  CHECK(firmware_variant(mp0_15_0_0, true, false, 0) == FirmwareVariant::kPlain);
  CHECK(firmware_variant(mp0_15_0_0, true, false, 1u << 6) == FirmwareVariant::kAlternative);
  CHECK(firmware_variant(mp0_15_0_9, true, false, 1u << 28) == FirmwareVariant::kPreproduction);
  CHECK(firmware_variant(mp0_15_0_9, true, false, (1u << 28) | (1u << 6)) == FirmwareVariant::kUnknown);
  CHECK(firmware_variant(mp0_15_0_0, true, false, 0xFFFFFFFFu) == FirmwareVariant::kPlain);   // unreachable register
  CHECK(firmware_variant(mp0_13, true, false, 1u << 6) == FirmwareVariant::kPlain);            // other PSP versions
  CHECK(firmware_variant(mp0_15_0_0, false, false, 1u << 6) == FirmwareVariant::kPlain);       // PSP does not load
  CHECK(firmware_variant(mp0_15_0_0, true, true, 1u << 6) == FirmwareVariant::kPlain);         // VF
  CHECK(firmware_variant(IpVersion{15, 0, 0, 1, 2}, true, false, 1u << 6) == FirmwareVariant::kAlternative);   // variant/subrev ignored
  CHECK(kMpaspC2pmsg63 == 0x7F);
  FirmwareName n;
  CHECK(firmware_name_with_variant("amdgpu/gc_11_7_0_mes_2.bin", FirmwareVariant::kAlternative, &n) && same(n, "amdgpu/gc_11_7_0_mes_2_l.bin"));
  CHECK(firmware_name_with_variant("amdgpu/gc_11_7_0_mes_2.bin", FirmwareVariant::kPreproduction, &n) && same(n, "amdgpu/gc_11_7_0_mes_2_p.bin"));
  CHECK(firmware_name_with_variant("amdgpu/gc_11_7_0_pfp.bin", FirmwareVariant::kPlain, &n) && same(n, "amdgpu/gc_11_7_0_pfp.bin"));
  CHECK(!firmware_name_with_variant("amdgpu/gc_11_7_0_pfp.bin", FirmwareVariant::kUnknown, &n));
  CHECK(!firmware_name_with_variant("amdgpu/gc_11_7_0_pfp.fw", FirmwareVariant::kAlternative, &n));
  CHECK(!firmware_name_with_variant("bin", FirmwareVariant::kAlternative, &n));
  const std::string longname = "amdgpu/" + std::string(52, 'x') + ".bin";   // 63 characters: fits, the suffix does not
  CHECK(firmware_name_with_variant(StringView(longname.c_str()), FirmwareVariant::kPlain, &n));
  CHECK(!firmware_name_with_variant(StringView(longname.c_str()), FirmwareVariant::kAlternative, &n));
  CHECK(imu_image_optional(IpVersion{11, 7, 0}, true) && imu_image_optional(IpVersion{11, 7, 1}, true));
  CHECK(!imu_image_optional(IpVersion{11, 7, 0}, false) && !imu_image_optional(IpVersion{11, 5, 0}, true));
}

void test_names() {
  FirmwareName n;
  PciIdentity raven{0x1002, 0x15DD, 0x00, 3, 0};
  CHECK(gpu_info_firmware_name(Chip::kVega10, raven, &n) && same(n, "amdgpu/vega10_gpu_info.bin"));
  CHECK(gpu_info_firmware_name(Chip::kRaven, raven, &n) && same(n, "amdgpu/raven_gpu_info.bin"));
  raven.revision = 0x08;
  CHECK(gpu_info_firmware_name(Chip::kRaven, raven, &n) && same(n, "amdgpu/raven2_gpu_info.bin"));
  PciIdentity picasso{0x1002, 0x15D8, 0x00, 3, 0};
  CHECK(gpu_info_firmware_name(Chip::kRaven, picasso, &n) && same(n, "amdgpu/picasso_gpu_info.bin"));
  CHECK(gpu_info_firmware_name(Chip::kArcturus, raven, &n) && same(n, "amdgpu/arcturus_gpu_info.bin"));
  CHECK(gpu_info_firmware_name(Chip::kNavi12, raven, &n) && same(n, "amdgpu/navi12_gpu_info.bin"));
  CHECK(gpu_info_firmware_name(Chip::kVega12, raven, &n) && same(n, "amdgpu/vega12_gpu_info.bin"));
  CHECK(!gpu_info_firmware_name(Chip::kVega20, raven, &n));
  CHECK(!gpu_info_firmware_name(Chip::kNavi10, raven, &n));
  CHECK(!gpu_info_firmware_name(Chip::kIpDiscovery, raven, &n));

  MesFirmwareNames mes;
  CHECK(mes_scheduler_firmware_names(IpVersion{11, 0, 3}, false, &mes) && mes.count == 2);
  CHECK(same(mes.names[0], "amdgpu/gc_11_0_3_mes_2.bin") && same(mes.names[1], "amdgpu/gc_11_0_3_mes.bin"));
  CHECK(mes_scheduler_firmware_names(IpVersion{11, 5, 1}, false, &mes) && same(mes.names[0], "amdgpu/gc_11_5_1_mes_2.bin"));
  CHECK(mes_scheduler_firmware_names(IpVersion{12, 0, 1}, false, &mes) && mes.count == 1 && same(mes.names[0], "amdgpu/gc_12_0_1_mes.bin"));
  CHECK(mes_scheduler_firmware_names(IpVersion{12, 0, 1}, true, &mes) && mes.count == 1 && same(mes.names[0], "amdgpu/gc_12_0_1_uni_mes.bin"));
  CHECK(mes_scheduler_firmware_names(IpVersion{12, 0, 0}, true, &mes) && same(mes.names[0], "amdgpu/gc_12_0_0_uni_mes.bin"));
  CHECK(mes_scheduler_firmware_names(IpVersion{12, 1, 0}, false, &mes) && same(mes.names[0], "amdgpu/gc_12_1_0_uni_mes.bin"));
  CHECK(!mes_scheduler_firmware_names(IpVersion{12, 0, 2}, true, &mes));
  CHECK(!mes_scheduler_firmware_names(IpVersion{10, 3, 0}, false, &mes));
  CHECK(mes_kiq_firmware_name(IpVersion{11, 0, 0}, false, &n) && same(n, "amdgpu/gc_11_0_0_mes1.bin"));
  CHECK(mes_kiq_firmware_name(IpVersion{12, 0, 0}, false, &n) && same(n, "amdgpu/gc_12_0_0_mes1.bin"));
  CHECK(!mes_kiq_firmware_name(IpVersion{12, 0, 0}, true, &n));
  CHECK(!mes_kiq_firmware_name(IpVersion{12, 1, 0}, false, &n));
  CHECK(!mes_kiq_firmware_name(IpVersion{9, 4, 3}, false, &n));
  CHECK(!mes_unified(IpVersion{11, 0, 0}, true));
  CHECK(mes_unified(IpVersion{12, 0, 0}, true) && !mes_unified(IpVersion{12, 0, 0}, false));
  CHECK(mes_unified(IpVersion{12, 1, 0}, false));
}

void test_load_method() {
  CHECK(default_load_method(Chip::kTahiti) == FirmwareLoadMethod::kDirect);
  CHECK(default_load_method(Chip::kHawaii) == FirmwareLoadMethod::kDirect);
  CHECK(default_load_method(Chip::kCarrizo) == FirmwareLoadMethod::kSmu);
  CHECK(default_load_method(Chip::kStoney) == FirmwareLoadMethod::kSmu);
  CHECK(default_load_method(Chip::kTopaz) == FirmwareLoadMethod::kSmu);
  CHECK(default_load_method(Chip::kPolaris12) == FirmwareLoadMethod::kSmu);
  CHECK(default_load_method(Chip::kVega10) == FirmwareLoadMethod::kPsp);
  CHECK(default_load_method(Chip::kNavi10) == FirmwareLoadMethod::kPsp);
  CHECK(default_load_method(Chip::kIpDiscovery) == FirmwareLoadMethod::kPsp);
  CHECK(choose_load_method(Chip::kVega10, IpVersion{9, 0, 1}, FirmwareLoadMethod::kDirect) == FirmwareLoadMethod::kDirect);
  CHECK(choose_load_method(Chip::kTahiti, IpVersion{6, 0, 0}, FirmwareLoadMethod::kPsp) == FirmwareLoadMethod::kDirect);
  CHECK(choose_load_method(Chip::kNavi10, IpVersion{10, 1, 10}, FirmwareLoadMethod::kSmu) == FirmwareLoadMethod::kPsp);
  CHECK(choose_load_method(Chip::kIpDiscovery, IpVersion{11, 0, 0}, FirmwareLoadMethod::kRlcBackdoorAuto) == FirmwareLoadMethod::kRlcBackdoorAuto);
  CHECK(choose_load_method(Chip::kNavi10, IpVersion{10, 1, 10}, FirmwareLoadMethod::kRlcBackdoorAuto) == FirmwareLoadMethod::kPsp);
  CHECK(choose_load_method(Chip::kFiji, IpVersion{8, 0, 3}, Optional<FirmwareLoadMethod>()) == FirmwareLoadMethod::kSmu);
}

struct FakeGrbm final : IGrbmSelect {
  void select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) override { calls.push_back({me, pipe, queue, vmid}); }
  std::vector<std::vector<uint32_t>> calls;
};

void test_version_word() {
  const MesVersion v = decode_mes_version(0x05046123u);
  CHECK(v.scheduler == 0x123 && v.api == 0x046 && v.feature_level == 0x05);
  FakeAmdCoreDevice dev(0x20000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  FakeGrbm grbm;
  dev.bar.define(0xA849 * 4).on_read([&](uint64_t) -> uint64_t { return grbm.calls.back()[1] == 1 ? 0x22 : 0x11; });
  CHECK(read_running_mes_version(mmio, grbm, 0xA849, MesPipe::kKiq) == 0x22);
  CHECK(grbm.calls.size() == 2 && grbm.calls[0] == std::vector<uint32_t>({3, 1, 0, 0}) && grbm.calls[1] == std::vector<uint32_t>({0, 0, 0, 0}));
  CHECK(read_running_mes_version(mmio, grbm, 0xA849, MesPipe::kScheduler) == 0x11);
}

void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}

// A MES v1.0 image: 72-byte header in a 256-byte header union, ucode at 256 (128 bytes), data at 384 (64 bytes).
std::vector<uint8_t> make_mes_image() {
  std::vector<uint8_t> b(448, 0);
  put32(b, 0, 448);
  put32(b, 4, 72);
  put16(b, 8, 1);
  put16(b, 10, 0);
  put16(b, 12, 11);
  put16(b, 14, 4);
  put32(b, 16, 0x7A);
  put32(b, 20, 128);
  put32(b, 24, 256);
  put32(b, 32, 0x7A);        // ucode version
  put32(b, 36, 128);         // ucode size
  put32(b, 40, 256);         // ucode offset
  put32(b, 44, 0x7B);        // data version
  put32(b, 48, 64);          // data size
  put32(b, 52, 384);         // data offset
  put32(b, 56, 0x00003000);  // ucode start lo
  put32(b, 60, 0x1);         // ucode start hi
  put32(b, 64, 0x00100000);  // data start lo
  put32(b, 68, 0x2);         // data start hi
  for (size_t i = 256; i < 448; ++i) b[i] = static_cast<uint8_t>(i);
  put32(b, 256 + 24 * 4, 0xABCDE07Cu);   // dword 24 of the payload: version 0x07C
  return b;
}

void test_mes_image() {
  std::vector<uint8_t> img = make_mes_image();
  MesImage m;
  CHECK(parse_mes_image(ConstByteView(img.data(), img.size()), &m) == FirmwareImageError::kNone);
  CHECK(m.common.size_bytes == 448 && m.common.header_size_bytes == 72 && m.common.ip_major == 11 && m.common.ip_minor == 4);
  CHECK(m.ucode_version == 0x7A && m.data_version == 0x7B);
  CHECK(m.ucode.size() == 128 && m.ucode.data() == img.data() + 256);
  CHECK(m.data.size() == 64 && m.data.data() == img.data() + 384);
  CHECK(m.ucode_start_address == 0x100003000ull && m.data_start_address == 0x200100000ull);
  CHECK(m.image_version == 0x07C);
  // Lying fields.
  std::vector<uint8_t> bad = img;
  put32(bad, 0, 447);
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kSizeMismatch);
  bad = img;
  put16(bad, 8, 2);
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kBadHeader);
  bad = img;
  put32(bad, 4, 40);
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kBadHeader);
  bad = img;
  put32(bad, 40, 0xFFFFFFF0u);   // ucode offset past the end (and wrapping)
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kBadSection);
  bad = img;
  put32(bad, 48, 65);            // data runs one byte past the end
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kBadSection);
  bad = img;
  put32(bad, 36, 0);
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kBadSection);
  bad = img;
  put32(bad, 24, 400);           // payload too short for dword 24
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kBadSection);
  bad = img;
  put32(bad, 24, 16);            // payload inside the header
  CHECK(parse_mes_image(ConstByteView(bad.data(), bad.size()), &m) == FirmwareImageError::kBadSection);
  // Truncation at every length: never a success, never a read past the end (ASan).
  for (size_t n = 0; n < img.size(); ++n) {
    std::vector<uint8_t> t(img.begin(), img.begin() + n);
    if (n >= 4) put32(t, 0, static_cast<uint32_t>(n));   // even with a size that agrees
    CHECK(parse_mes_image(ConstByteView(t.data(), t.size()), &m) != FirmwareImageError::kNone);
  }
  CHECK(parse_mes_image(ConstByteView(), &m) == FirmwareImageError::kTruncated);
  // Every single bit flipped: either refused, or parsed into views inside the file.
  for (size_t bit = 0; bit < img.size() * 8; ++bit) {
    std::vector<uint8_t> f = img;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    MesImage r;
    if (parse_mes_image(ConstByteView(f.data(), f.size()), &r) == FirmwareImageError::kNone) {
      CHECK(r.ucode.data() >= f.data() && r.ucode.data() + r.ucode.size() <= f.data() + f.size());
      CHECK(r.data.data() >= f.data() && r.data.data() + r.data.size() <= f.data() + f.size());
    }
  }
  CommonFirmwareHeader h;
  CHECK(parse_common_header(ConstByteView(img.data(), 31), &h) == FirmwareImageError::kTruncated);
}

}  // namespace

int main() {
  test_variants();
  test_names();
  test_load_method();
  test_version_word();
  test_mes_image();
  if (g_failed) {
    printf("AmdCoreFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreFirmwareTest: all passed\n");
  return 0;
}
