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

// Host test of the GC 11 firmware names and headers (Navi3x.md 8.1, 8.2, 8.3, 10.7 step 1): names per engine, board and signing variant;
// IMU v1.0 and SDMA v2.0 images built by hand, then every truncated prefix and every single-bit flip of them; the RS64/F32 choice; the
// MES version word.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmware.hpp"

using namespace hardware::amd_navi3x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

bool name_is(const FirmwareNames& n, uint32_t i, const char* text) { return i < n.count && n.names[i] == StringView(text); }

void test_names() {
  FirmwareNames n;
  const FirmwareBoard plain{0x744C, 0xC8};
  const FirmwareVariant p = FirmwareVariant::kPlain;
  CHECK(firmware_names(FirmwareEngine::kPfp, v(11, 0, 0), v(6, 0, 0), plain, p, &n) && n.count == 1 && name_is(n, 0, "amdgpu/gc_11_0_0_pfp.bin"));
  CHECK(firmware_names(FirmwareEngine::kMe, v(11, 5, 1), v(6, 1, 1), plain, p, &n) && name_is(n, 0, "amdgpu/gc_11_5_1_me.bin"));
  CHECK(firmware_names(FirmwareEngine::kMec, v(11, 0, 3), v(6, 0, 3), plain, p, &n) && name_is(n, 0, "amdgpu/gc_11_0_3_mec.bin"));
  CHECK(firmware_names(FirmwareEngine::kRlc, v(11, 0, 0), v(6, 0, 0), plain, p, &n) && name_is(n, 0, "amdgpu/gc_11_0_0_rlc.bin"));
  CHECK(firmware_names(FirmwareEngine::kRlc, v(11, 0, 0), v(6, 0, 0), FirmwareBoard{0x744C, 0xCE}, p, &n) &&
        name_is(n, 0, "amdgpu/gc_11_0_0_rlc_1.bin"));
  CHECK(firmware_names(FirmwareEngine::kRlc, v(11, 0, 0), v(6, 0, 0), FirmwareBoard{0x744B, 0x00}, p, &n) &&
        name_is(n, 0, "amdgpu/gc_11_0_0_rlc_kicker.bin"));
  CHECK(firmware_names(FirmwareEngine::kImu, v(11, 0, 0), v(6, 0, 0), FirmwareBoard{0x744B, 0x00}, p, &n) &&
        name_is(n, 0, "amdgpu/gc_11_0_0_imu_kicker.bin"));
  CHECK(firmware_names(FirmwareEngine::kImu, v(11, 0, 0), v(6, 0, 0), FirmwareBoard{0x744B, 0x01}, p, &n) &&
        name_is(n, 0, "amdgpu/gc_11_0_0_imu.bin"));
  CHECK(firmware_names(FirmwareEngine::kMesScheduler, v(11, 0, 2), v(6, 0, 2), plain, p, &n) && n.count == 2 &&
        name_is(n, 0, "amdgpu/gc_11_0_2_mes_2.bin") && name_is(n, 1, "amdgpu/gc_11_0_2_mes.bin"));
  CHECK(firmware_names(FirmwareEngine::kMesKiq, v(11, 0, 2), v(6, 0, 2), plain, p, &n) && name_is(n, 0, "amdgpu/gc_11_0_2_mes1.bin"));
  CHECK(firmware_names(FirmwareEngine::kToc, v(11, 0, 0), v(6, 0, 0), plain, p, &n) && name_is(n, 0, "amdgpu/gc_11_0_0_toc.bin"));
  CHECK(!firmware_names(FirmwareEngine::kToc, v(11, 0, 2), v(6, 0, 2), plain, p, &n) && n.count == 0);
  CHECK(firmware_names(FirmwareEngine::kSdma, v(11, 0, 0), v(6, 0, 0), plain, p, &n) && name_is(n, 0, "amdgpu/sdma_6_0_0.bin"));
  CHECK(firmware_names(FirmwareEngine::kSdma, v(11, 7, 0), v(6, 1, 4), plain, FirmwareVariant::kAlternative, &n) &&
        name_is(n, 0, "amdgpu/sdma_6_1_4_l.bin"));
  CHECK(firmware_names(FirmwareEngine::kMesScheduler, v(11, 7, 1), v(6, 1, 4), plain, FirmwareVariant::kPreproduction, &n) &&
        name_is(n, 0, "amdgpu/gc_11_7_1_mes_2_p.bin") && name_is(n, 1, "amdgpu/gc_11_7_1_mes_p.bin"));
  // The kicker and rlc_1 names are Navi 31 only.
  CHECK(firmware_names(FirmwareEngine::kRlc, v(11, 0, 3), v(6, 0, 3), FirmwareBoard{0x744B, 0x00}, p, &n) &&
        name_is(n, 0, "amdgpu/gc_11_0_3_rlc.bin"));
  // Refused: the unknown signing combination, a version outside GC 11, an SDMA that is not 6.
  CHECK(!firmware_names(FirmwareEngine::kPfp, v(11, 7, 0), v(6, 1, 4), plain, FirmwareVariant::kUnknown, &n));
  CHECK(!firmware_names(FirmwareEngine::kPfp, v(10, 3, 0), v(5, 2, 0), plain, p, &n));
  CHECK(!firmware_names(FirmwareEngine::kSdma, v(11, 0, 0), v(5, 2, 0), plain, p, &n));
  // 8.1 / 8.3: the IMU file is optional on APUs with PSP load only.
  CHECK(imu_file_optional(chip_info(Chip::kStrixHalo), true) && !imu_file_optional(chip_info(Chip::kStrixHalo), false));
  CHECK(!imu_file_optional(chip_info(Chip::kNavi31), true) && kApuImuAssumedBytes == 66304);
}

void put32(std::vector<uint8_t>& b, size_t at, uint32_t value) {
  if (b.size() < at + 4) b.resize(at + 4);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put16(std::vector<uint8_t>& b, size_t at, uint16_t value) {
  b[at] = static_cast<uint8_t>(value);
  b[at + 1] = static_cast<uint8_t>(value >> 8);
}

// A file of `total` bytes with the common header: header version, payload [payload, payload + ucode_bytes).
std::vector<uint8_t> common(uint32_t total, uint16_t major, uint16_t minor, uint32_t payload, uint32_t ucode_bytes) {
  std::vector<uint8_t> b(total, 0);
  put32(b, 0x00, total);
  put32(b, 0x04, 0x40);
  put16(b, 0x08, major);
  put16(b, 0x0A, minor);
  put16(b, 0x0C, 11);
  put32(b, 0x10, 0x123);
  put32(b, 0x14, ucode_bytes);
  put32(b, 0x18, payload);
  for (uint32_t i = payload; i < payload + ucode_bytes && i < total; ++i) b[i] = static_cast<uint8_t>(i * 7);
  return b;
}

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

bool inside(ConstByteView part, const std::vector<uint8_t>& file) {
  if (part.empty()) return true;
  return part.data() >= file.data() && part.data() + part.size() <= file.data() + file.size();
}

std::vector<uint8_t> imu_image() {
  std::vector<uint8_t> b = common(0x100 + 0x40 + 0x20, 1, 0, 0x100, 0x60);
  put32(b, 0x20, 0x40);    // IRAM bytes
  put32(b, 0x24, 0x100);   // IRAM offset (as the header gives it)
  put32(b, 0x28, 0x20);    // DRAM bytes
  put32(b, 0x2C, 0x140);
  return b;
}

std::vector<uint8_t> sdma_image() {
  std::vector<uint8_t> b = common(0x300, 2, 0, 0x100, 0x100);
  put32(b, 0x20, 0x5);      // feature version
  put32(b, 0x24, 0x80);     // ctx_ucode_size_bytes
  put32(b, 0x28, 0x70);     // ctx_jt_offset
  put32(b, 0x2C, 0x10);     // ctx_jt_size
  put32(b, 0x30, 0x200);    // ctl_ucode_offset (from the file start)
  put32(b, 0x34, 0x60);     // ctl_ucode_size_bytes
  put32(b, 0x38, 0x50);     // ctl_jt_offset
  put32(b, 0x3C, 0x10);     // ctl_jt_size
  return b;
}

void test_imu() {
  const std::vector<uint8_t> file = imu_image();
  ImuV1 imu;
  CHECK(parse_imu_v1(view(file), &imu) == HeaderError::None);
  CHECK(imu.iram.size() == 0x40 && imu.iram.data() == file.data() + 0x100);
  CHECK(imu.dram.size() == 0x20 && imu.dram.data() == file.data() + 0x140);
  CHECK(imu.iram_offset_field == 0x100 && imu.dram_offset_field == 0x140 && imu.header.ucode_version == 0x123);
  // Wrong header version, sizes that are not dwords, a DRAM image past the end.
  std::vector<uint8_t> bad = file;
  put16(bad, 0x08, 2);
  CHECK(parse_imu_v1(view(bad), &imu) == HeaderError::BadVersion);
  bad = file;
  put32(bad, 0x20, 0x41);
  CHECK(parse_imu_v1(view(bad), &imu) == HeaderError::BadOffset);
  bad = file;
  put32(bad, 0x28, 0x24);
  CHECK(parse_imu_v1(view(bad), &imu) == HeaderError::BadOffset);
  bad = file;
  put32(bad, 0x20, 0xFFFFFFFC);
  CHECK(parse_imu_v1(view(bad), &imu) == HeaderError::BadOffset);
  // Every truncated prefix is refused; every single-bit flip either is refused or yields views inside the file.
  for (size_t n = 0; n < file.size(); ++n) {
    std::vector<uint8_t> cut(file.begin(), file.begin() + n);
    CHECK(parse_imu_v1(view(cut), &imu) != HeaderError::None);
  }
  for (size_t bit = 0; bit < file.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    ImuV1 out;
    if (parse_imu_v1(view(flipped), &out) == HeaderError::None) CHECK(inside(out.iram, flipped) && inside(out.dram, flipped));
  }
}

void test_sdma() {
  const std::vector<uint8_t> file = sdma_image();
  SdmaV2 sdma;
  CHECK(parse_sdma_v2(view(file), &sdma) == HeaderError::None);
  CHECK(sdma.feature_version == 5);
  CHECK(sdma.context_thread.data() == file.data() + 0x100 && sdma.context_thread.size() == 0x80);
  CHECK(sdma.control_thread.data() == file.data() + 0x200 && sdma.control_thread.size() == 0x60);
  CHECK(sdma.context_direct.data() == file.data() + 0x100 && sdma.context_direct.size() == 0x80);   // (0x70 + 0x10) / 4 dwords
  CHECK(sdma.control_direct.data() == file.data() + 0x200 && sdma.control_direct.size() == 0x60);
  std::vector<uint8_t> bad = file;
  put32(bad, 0x30, 0x2C0);   // control thread past the end
  CHECK(parse_sdma_v2(view(bad), &sdma) == HeaderError::BadOffset);
  bad = file;
  put32(bad, 0x38, 0xFFFFFFF0);   // a jump-table end that would wrap in 32 bits
  CHECK(parse_sdma_v2(view(bad), &sdma) == HeaderError::BadOffset);
  bad = file;
  put16(bad, 0x08, 1);
  CHECK(parse_sdma_v2(view(bad), &sdma) == HeaderError::BadVersion);
  for (size_t n = 0; n < file.size(); ++n) {
    std::vector<uint8_t> cut(file.begin(), file.begin() + n);
    CHECK(parse_sdma_v2(view(cut), &sdma) != HeaderError::None);
  }
  for (size_t bit = 0; bit < file.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    SdmaV2 out;
    if (parse_sdma_v2(view(flipped), &out) == HeaderError::None) {
      CHECK(inside(out.context_thread, flipped) && inside(out.control_thread, flipped));
      CHECK(inside(out.context_direct, flipped) && inside(out.control_direct, flipped));
    }
  }
}

void test_cp_architecture_and_mes_version() {
  CpArchitecture arch = CpArchitecture::kF32;
  std::vector<uint8_t> pfp = common(0x80, 2, 0, 0x40, 0x40);
  CHECK(cp_architecture(view(pfp), &arch) == HeaderError::None && arch == CpArchitecture::kRs64);
  pfp = common(0x80, 1, 0, 0x40, 0x40);
  CHECK(cp_architecture(view(pfp), &arch) == HeaderError::None && arch == CpArchitecture::kF32);
  pfp = common(0x80, 2, 1, 0x40, 0x40);
  CHECK(cp_architecture(view(pfp), &arch) == HeaderError::BadVersion);
  pfp.resize(0x10);
  CHECK(cp_architecture(view(pfp), &arch) == HeaderError::Truncated);

  std::vector<uint8_t> mes(0x164, 0);
  put32(mes, kMesFileVersionOffset, 0xABCD5079);
  uint32_t version = 0;
  CHECK(kMesFileVersionOffset == 0x160 && mes_file_version(view(mes), &version) && version == 0x079);
  mes.resize(0x163);
  version = 7;
  CHECK(!mes_file_version(view(mes), &version) && version == 7);
}

// rlc v2.4: every part placed after the header, each word at 0x20 + 4 x its position in the header.
std::vector<uint8_t> rlc_image(uint16_t minor) {
  std::vector<uint8_t> b = common(0x1C0, 2, minor, 0x100, 0x40);
  auto word = [&b](uint32_t index, uint32_t value) { put32(b, 0x20 + 4 * index, value); };
  word(0, 0x11);                       // feature version
  word(1, 0x2), word(2, 0x3);          // jt offset, size
  word(6, 95), word(7, 96), word(8, 182), word(9, 203);
  word(10, 8), word(11, 0x1B0);        // reg_list_format
  word(18, 0x77);                      // direct register-list length
  word(19, 1), word(20, 2), word(21, 6), word(22, 0x188);   // CNTL list (not whole dwords: never loaded by registers)
  word(23, 3), word(24, 4), word(25, 4), word(26, 0x190);   // GPM list
  word(27, 5), word(28, 6), word(29, 4), word(30, 0x194);   // SRM list
  word(31, 0x20), word(32, 0x140), word(33, 0x10), word(34, 0x160);   // IRAM, DRAM
  word(35, 7), word(36, 8), word(37, 0x10), word(38, 0x170);  // RLCP
  word(39, 9), word(40, 10), word(41, 8), word(42, 0x180);    // RLCV
  word(43, 4), word(44, 0x198);        // global tap delays
  for (uint32_t se = 0; se < 4; ++se) word(45 + 2 * se, 4), word(46 + 2 * se, 0x19C + 4 * se);
  return b;
}

bool at(ConstByteView part, const std::vector<uint8_t>& file, size_t offset, size_t bytes) {
  return part.size() == bytes && (bytes == 0 || part.data() == file.data() + offset);
}

void test_rlc() {
  const std::vector<uint8_t> file = rlc_image(4);
  RlcV2 r;
  CHECK(parse_rlc_v2(view(file), &r) == HeaderError::None);
  CHECK(r.minor == 4 && r.feature_version == 0x11 && r.jt_offset == 2 && r.jt_size == 3 && at(r.rlc_g, file, 0x100, 0x40));
  CHECK(r.reg_restore_list_size == 95 && r.reg_list_format_start == 96 && r.reg_list_format_separate_start == 182 &&
        r.starting_offsets_start == 203);
  CHECK(at(r.reg_list_format, file, 0x1B0, 8) && r.reg_list.empty() && r.reg_list_separate.empty());
  CHECK(r.reg_list_format_direct_reg_list_length == 0x77);
  CHECK(r.restore_list_cntl.version == 1 && r.restore_list_cntl.feature_version == 2 && at(r.restore_list_cntl.bytes, file, 0x188, 6));
  CHECK(at(r.restore_list_gpm.bytes, file, 0x190, 4) && r.restore_list_srm.version == 5 && at(r.restore_list_srm.bytes, file, 0x194, 4));
  CHECK(at(r.iram, file, 0x140, 0x20) && at(r.dram, file, 0x160, 0x10));
  CHECK(r.rlcp.version == 7 && r.rlcp.feature_version == 8 && at(r.rlcp.bytes, file, 0x170, 0x10));
  CHECK(r.rlcv.version == 9 && at(r.rlcv.bytes, file, 0x180, 8));
  CHECK(at(r.global_tap_delays, file, 0x198, 4) && at(r.se_tap_delays[3], file, 0x1A8, 4));

  // Older minors read only their own words: v2.2 has IRAM/DRAM but no RLCP; v2.0 has no lists.
  std::vector<uint8_t> v22 = rlc_image(2);
  CHECK(parse_rlc_v2(view(v22), &r) == HeaderError::None && r.minor == 2 && !r.iram.empty() && r.rlcp.bytes.empty() &&
        r.global_tap_delays.empty());
  std::vector<uint8_t> v20 = rlc_image(0);
  CHECK(parse_rlc_v2(view(v20), &r) == HeaderError::None && r.restore_list_cntl.bytes.empty() && r.iram.empty());
  // v2.5 and v3 are not this layout; v1 is not v2.
  CHECK(parse_rlc_v2(view(rlc_image(5)), &r) == HeaderError::BadVersion);
  std::vector<uint8_t> v1 = common(0x1C0, 1, 0, 0x100, 0x40);
  CHECK(parse_rlc_v2(view(v1), &r) == HeaderError::BadVersion);
  // An IRAM that is not whole dwords, a part that leaves the file, a payload that is not whole dwords.
  std::vector<uint8_t> bad = file;
  put32(bad, 0x20 + 4 * 31, 0x1E);
  CHECK(parse_rlc_v2(view(bad), &r) == HeaderError::BadOffset);
  bad = file;
  put32(bad, 0x20 + 4 * 42, 0xFFFFFFFC);
  CHECK(parse_rlc_v2(view(bad), &r) == HeaderError::BadOffset);
  bad = file;
  put32(bad, 0x14, 0x3E);
  CHECK(parse_rlc_v2(view(bad), &r) == HeaderError::BadOffset);
  // Every truncated prefix; every single-bit flip either refused or with every view inside the file.
  for (size_t n = 0; n < file.size(); ++n) {
    std::vector<uint8_t> cut(file.begin(), file.begin() + static_cast<long>(n));
    CHECK(parse_rlc_v2(view(cut), &r) != HeaderError::None);
  }
  for (size_t bit = 0; bit < file.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    RlcV2 f;
    if (parse_rlc_v2(view(flipped), &f) != HeaderError::None) continue;
    CHECK(inside(f.rlc_g, flipped) && inside(f.iram, flipped) && inside(f.dram, flipped) && inside(f.rlcp.bytes, flipped) &&
          inside(f.rlcv.bytes, flipped) && inside(f.restore_list_srm.bytes, flipped) && inside(f.se_tap_delays[3], flipped) &&
          inside(f.reg_list_format, flipped));
    CHECK((f.rlc_g.size() & 3) == 0 && (f.iram.size() & 3) == 0 && (f.rlcv.bytes.size() & 3) == 0);
  }
}

}  // namespace

int main() {
  test_rlc();
  test_names();
  test_imu();
  test_sdma();
  test_cp_architecture_and_mes_version();
  if (g_failed) {
    printf("AmdNavi3xFirmwareTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xFirmwareTest: all passed\n");
  return 0;
}
