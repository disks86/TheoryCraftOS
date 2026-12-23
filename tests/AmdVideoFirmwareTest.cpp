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

// Host test of the AMD video firmware parsing (AmdVideoFirmware) against docs/Hardware/AMD/VideoCodecs.md section 8: the common header on
// hand-built images, every truncated prefix and every single-bit flip, the version words with values worked out by hand, the UVD 3.1 key
// select and the VCE 1.0 signature table and buffer layout.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"

using namespace hardware;
using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void le32(std::vector<uint8_t>& v, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
void le16(std::vector<uint8_t>& v, size_t at, uint16_t value) {
  v[at] = static_cast<uint8_t>(value);
  v[at + 1] = static_cast<uint8_t>(value >> 8);
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// A file: header (32 bytes, header_size 0x40), padding, microcode of `ucode` bytes at 0x100, then `tail` bytes.
std::vector<uint8_t> make_file(uint32_t ucode, uint32_t tail, uint32_t version) {
  std::vector<uint8_t> f(0x100 + ucode + tail, 0);
  le32(f, 0x00, static_cast<uint32_t>(f.size()));
  le32(f, 0x04, 0x40);
  le16(f, 0x08, 1);
  le16(f, 0x0C, 4);
  le32(f, 0x10, version);
  le32(f, 0x14, ucode);
  le32(f, 0x18, 0x100);
  le32(f, 0x1C, 0x12345678);
  for (uint32_t i = 0; i < ucode + tail; ++i) f[0x100 + i] = static_cast<uint8_t>(i * 7 + 1);
  return f;
}

void test_header() {
  const std::vector<uint8_t> file = make_file(0x80, 0x10, 0x01234567);
  FirmwareHeader h;
  CHECK(parse_firmware_header(view(file), &h) == FirmwareError::None);
  CHECK_EQ(h.size_bytes, file.size());
  CHECK_EQ(h.ucode_version, 0x01234567);
  CHECK_EQ(h.ucode_size_bytes, 0x80);
  CHECK_EQ(h.ip_version_major, 4);
  CHECK_EQ(h.crc32, 0x12345678);
  ConstByteView image;
  CHECK(firmware_image(view(file), h, EngineKind::Vcn, &image) && image.size() == 0x80 && image[0] == 1);
  CHECK(firmware_image(view(file), h, EngineKind::Vce, &image) && image.size() == 0x90);   // VCE: to the end of the file

  // Every truncated prefix is refused (the size field no longer matches, or the header itself is short).
  for (size_t n = 0; n < file.size(); ++n) {
    FirmwareHeader t;
    const FirmwareError e = parse_firmware_header(ConstByteView(file.data(), n), &t);
    CHECK(e != FirmwareError::None);
    if (n < kFirmwareHeaderBytes) CHECK(e == FirmwareError::Truncated);
  }
  // Every single-bit flip: either refused, or accepted with the microcode still inside the file.
  uint32_t accepted = 0;
  for (size_t bit = 0; bit < file.size() * 8; ++bit) {
    std::vector<uint8_t> f = file;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    FirmwareHeader t;
    if (parse_firmware_header(view(f), &t) != FirmwareError::None) continue;
    ++accepted;
    CHECK(uint64_t{t.ucode_array_offset_bytes} + t.ucode_size_bytes <= f.size());
    CHECK(t.header_size_bytes >= kFirmwareHeaderBytes && t.header_size_bytes <= f.size());
    ConstByteView part;
    if (firmware_image(view(f), t, EngineKind::Uvd, &part)) CHECK(part.size() == t.ucode_size_bytes);
  }
  CHECK(accepted > 0);   // flips in the payload and the crc are not the header's business

  // Specific rule breaks.
  std::vector<uint8_t> bad = file;
  le32(bad, 0x18, 0xFFFFFFF0);   // offset + size wraps
  CHECK(parse_firmware_header(view(bad), &h) == FirmwareError::UcodeOutside);
  bad = file;
  le32(bad, 0x14, static_cast<uint32_t>(file.size()));
  CHECK(parse_firmware_header(view(bad), &h) == FirmwareError::UcodeOutside);
  bad = file;
  le32(bad, 0x04, 8);
  CHECK(parse_firmware_header(view(bad), &h) == FirmwareError::HeaderSize);
  bad = file;
  le32(bad, 0x00, 7);
  CHECK(parse_firmware_header(view(bad), &h) == FirmwareError::SizeMismatch);
}

void test_load() {
  drivertest::DmaArena arena;
  const std::vector<uint8_t> good = make_file(0x40, 0, 0x0150a000);
  std::vector<uint8_t> broken = good;
  le32(broken, 0, 3);
  const driver::MemoryFirmwareSource::Image images[] = {{"amdgpu/vcn_4_0_5.bin", view(good)}, {"amdgpu/broken.bin", view(broken)}};
  driver::MemoryFirmwareSource source(images);
  ByteBuffer out(arena);
  FirmwareHeader h;
  uint32_t used = 99;
  const StringView names[] = {"amdgpu/vcn_4_0_6.bin", "amdgpu/vcn_4_0_5.bin"};
  CHECK(load_firmware(&source, names, out, &h, &used) == FirmwareError::None && used == 1 && out.size() == good.size());
  const StringView missing[] = {"amdgpu/none.bin"};
  CHECK(load_firmware(&source, missing, out, &h) == FirmwareError::NotFound);
  CHECK(load_firmware(nullptr, names, out, &h) == FirmwareError::NoSource);
  const StringView bad[] = {"amdgpu/broken.bin"};
  CHECK(load_firmware(&source, bad, out, &h) == FirmwareError::SizeMismatch && out.size() == 0);
  CHECK(strcmp(firmware_error_name(FirmwareError::NoChipEntry), "no signature entry for this chip") == 0);
}

void test_versions() {
  // UVD old format: family bits 7:0, minor 15:8, major 31:24.
  UvdFirmwareVersion u = decode_uvd_version(0x01504410, false);
  CHECK(u.family == 0x10 && u.minor == 0x44 && u.major == 0x01);
  CHECK_EQ(u.stored, uvd_stored(1, 0x44, 0x10));
  CHECK_EQ(u.max_sessions, 10);   // 1.68 < 1.80
  CHECK(decode_uvd_version(0x01005010, false).max_sessions == 40);   // minor 0x50
  CHECK(decode_uvd_version(0x02000000, false).max_sessions == 40);   // major > 1
  u = decode_uvd_version(0xC5004F00, true);   // split: enc_major 3, enc_minor 5, dec_minor 0x4F
  CHECK(u.split_format && u.enc_major == 3 && u.enc_minor == 5 && u.dec_minor == 0x4F && u.max_sessions == 40 && u.stored == 0xC5004F00);

  UvdFirmwareFeatures f = uvd_features(Chip::Polaris10, decode_uvd_version((1u << 24) | (66u << 8) | 15u, false));
  CHECK(f.too_old && f.context_buffer && !f.encode);
  f = uvd_features(Chip::Polaris11, decode_uvd_version((1u << 24) | (130u << 8) | 16u, false));
  CHECK(!f.too_old && f.encode && f.max_sessions == 40);
  CHECK(!uvd_features(Chip::Polaris11, decode_uvd_version((1u << 24) | (130u << 8) | 15u, false)).encode);
  CHECK(!uvd_features(Chip::VegaM, decode_uvd_version(0, false)).encode);   // a version word of 0 is older than 1.130.16
  CHECK(!uvd_features(Chip::Polaris12, decode_uvd_version((1u << 24) | (10u << 8) | 1u, false)).too_old);   // only Polaris 10/11
  CHECK(uvd_features(Chip::Tonga, decode_uvd_version((1u << 24) | (65u << 8) | 10u, false)).context_buffer);
  CHECK(!uvd_features(Chip::Tonga, decode_uvd_version((1u << 24) | (65u << 8) | 9u, false)).context_buffer);
  CHECK(!uvd_features(Chip::Fiji, decode_uvd_version((1u << 24) | (87u << 8) | 11u, false)).context_buffer);
  CHECK(uvd_features(Chip::Carrizo, decode_uvd_version((1u << 24) | (87u << 8) | 11u, false)).context_buffer);
  CHECK(uvd_features(Chip::Stoney, decode_uvd_version((1u << 24) | (37u << 8) | 15u, false)).context_buffer);
  CHECK(!uvd_features(Chip::Tahiti, decode_uvd_version(0x01FF0000, false)).context_buffer);

  // VCE: major 31:20, minor 19:8, binary id 7:0.
  VceFirmwareVersion v = decode_vce_version((52u << 20) | (8u << 8) | 3u);
  CHECK(v.major == 52 && v.minor == 8 && v.binary_id == 3 && v.stored == vce_stored(52, 8, 3));
  VceFirmwareFeatures vf = vce_features(Chip::Polaris10, v);
  CHECK(vf.create_preencode && vf.create_bytes == 0x40 && vf.rings == 3 && vf.vm_40bit && vf.vm_mode);
  vf = vce_features(Chip::Tonga, decode_vce_version((52u << 20) | (8u << 8) | 2u));
  CHECK(vf.rings == 2 && !vf.vm_mode);
  vf = vce_features(Chip::Fiji, decode_vce_version((51u << 20) | (99u << 8)));
  CHECK(!vf.create_preencode && vf.create_bytes == 0x30 && vf.rings == 2);
  vf = vce_features(Chip::Stoney, decode_vce_version((53u << 20) | (45u << 8)));
  CHECK(!vf.vm_40bit && vf.vm_mode);
  CHECK(vce_features(Chip::Kaveri, decode_vce_version(60u << 20)).rings == 2);
  CHECK(vce_features(Chip::Vega10, decode_vce_version(57u << 20)).rings == 3);

  // VCN new format: fw_rev 11:0, enc_minor 19:12, enc_major 23:20, dec 27:24, vep 31:28.
  VcnFirmwareVersion n = decode_vcn_version(0x2117A00Bu);
  CHECK(n.new_format && n.revision == 0x00B && n.enc_minor == 0x7A && n.enc_major == 1 && n.dec == 1 && n.vep == 2);
  n = decode_vcn_version(0x01044410u);
  CHECK(!n.new_format && n.old.major == 1 && n.old.minor == 0x44);
  // Encoder interface version: min(firmware enc_minor, own minor).
  Optional<uint32_t> iv = encoder_interface_version(IpVersion{3, 0, 0}, decode_vcn_version((1u << 20) | (12u << 12)));
  CHECK(iv.has_value() && iv.value() == ((1u << 16) | 12u));
  iv = encoder_interface_version(IpVersion{3, 0, 0}, decode_vcn_version((1u << 20) | (40u << 12)));
  CHECK(iv.has_value() && iv.value() == ((1u << 16) | 30u));
  iv = encoder_interface_version(IpVersion{4, 0, 5}, decode_vcn_version((1u << 20) | (22u << 12)));
  CHECK(iv.has_value() && iv.value() == ((1u << 16) | 15u));
  iv = encoder_interface_version(IpVersion{5, 0, 0}, decode_vcn_version((1u << 20) | (22u << 12)));
  CHECK(iv.has_value() && iv.value() == ((1u << 16) | 10u));
  iv = encoder_interface_version(IpVersion{1, 0, 0}, decode_vcn_version((1u << 20) | (8u << 12)));
  CHECK(iv.has_value() && iv.value() == ((1u << 16) | 8u));
  CHECK(!encoder_interface_version(IpVersion{2, 0, 0}, decode_vcn_version(0x01044410u)).has_value());   // old format reports none
  CHECK(!encoder_interface_version(IpVersion{4, 0, 3}, decode_vcn_version((1u << 20) | (8u << 12))).has_value());
  CHECK(!encoder_interface_version(IpVersion{3, 0, 33}, decode_vcn_version((1u << 20) | (8u << 12))).has_value());
}

void test_uvd31_key() {
  std::vector<uint8_t> image(0x200, 0);
  le32(image, 208, 0x40);
  le32(image, 208 + 0x40, 0xA5A5F00D);
  uint32_t key = 0;
  CHECK(uvd31_key_select(view(image), &key) && key == 0xA5A5F00D);
  le32(image, 208, 0x1F0);   // 208 + L + 4 past the end
  CHECK(!uvd31_key_select(view(image), &key));
  le32(image, 208, 0xFFFFFFFF);
  CHECK(!uvd31_key_select(view(image), &key));
  for (size_t n = 0; n < 212; ++n) CHECK(!uvd31_key_select(ConstByteView(image.data(), n), &key));
}

std::vector<uint8_t> make_vce1(uint32_t number, uint32_t length, uint32_t firmware_bytes) {
  std::vector<uint8_t> img(kVceSignatureTableBytes + firmware_bytes, 0);
  le32(img, 0, 0x11);
  le32(img, 4, length);
  le32(img, 8, number);
  const uint32_t ids[] = {0x01000014, 0x01000015, 0x01000016, 0x01000018};
  for (uint32_t i = 0; i < 4; ++i) {
    const size_t e = 12 + i * 40;
    le32(img, e, ids[i]);
    le32(img, e + 4, 0x100 + i);
    for (int b = 0; b < 16; ++b) img[e + 8 + b] = static_cast<uint8_t>(0x10 * (i + 1) + b);       // nonce
    for (int b = 0; b < 16; ++b) img[e + 24 + b] = static_cast<uint8_t>(0xF0 - 0x10 * i + b);     // sigval
  }
  for (uint32_t i = 0; i < firmware_bytes; ++i) img[kVceSignatureTableBytes + i] = static_cast<uint8_t>(i ^ 0x5A);
  return img;
}

void test_vce1() {
  CHECK(vce1_chip_id(Chip::Verde).has_value() && vce1_chip_id(Chip::Verde).value() == 0x01000015);
  CHECK(vce1_chip_id(Chip::Aruba).value() == 0x01000017 && !vce1_chip_id(Chip::Oland).has_value());

  const std::vector<uint8_t> img = make_vce1(4, 0x1000, 0x2000);
  Vce1Image parsed;
  CHECK(parse_vce1_image(view(img), 0x01000016, &parsed) == FirmwareError::None);
  CHECK(parsed.entry.keyselect == 0x102 && parsed.entry.nonce[0] == 0x30 && parsed.entry.sigval[15] == 0xD0 + 15);
  CHECK(parsed.length == 0x1000 && parsed.firmware.size() == 0x2000);
  CHECK(parse_vce1_image(view(img), 0x01000017, &parsed) == FirmwareError::NoChipEntry);
  CHECK(parse_vce1_image(view(make_vce1(2, 0x1000, 16)), 0x01000016, &parsed) == FirmwareError::NoChipEntry);   // entry 2 not in use
  CHECK(parse_vce1_image(view(make_vce1(9, 0x1000, 16)), 0x01000014, &parsed) == FirmwareError::BadTable);
  CHECK(parse_vce1_image(view(make_vce1(0xFFFFFFFF, 0x1000, 16)), 0x01000014, &parsed) == FirmwareError::BadTable);
  CHECK(parse_vce1_image(view(make_vce1(1, 0, kVce1FirmwareMax + 1)), 0x01000014, &parsed) == FirmwareError::TooLarge);
  for (size_t n = 0; n < kVceSignatureTableBytes; ++n) {
    CHECK(parse_vce1_image(ConstByteView(img.data(), n), 0x01000014, &parsed) != FirmwareError::None);
  }
  for (size_t bit = 0; bit < kVceSignatureTableBytes * 8; ++bit) {
    std::vector<uint8_t> f = img;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Vce1Image p;
    if (parse_vce1_image(view(f), 0x01000016, &p) == FirmwareError::None) CHECK(p.firmware.size() <= kVce1FirmwareMax);
  }

  // The VCPU buffer.
  CHECK(parse_vce1_image(view(img), 0x01000014, &parsed) == FirmwareError::None);
  std::vector<uint8_t> buffer(512 * 1024, 0xEE);   // left over from an earlier load: write_vce1_buffer clears it (8.2 step 2)
  CHECK(write_vce1_buffer(parsed, ByteView(buffer.data(), buffer.size())));
  for (size_t i = 0; i < 192; ++i) CHECK(buffer[i] == 0);
  CHECK(buffer[256 + 0x2000] == 0 && buffer[buffer.size() - 1] == 0);
  CHECK(buffer[192] == 0x10 && buffer[207] == 0x1F);                         // nonce
  CHECK(buffer[208] == 0x40 && buffer[209] == 0x10 && buffer[210] == 0 && buffer[211] == 0);   // length + 64 = 0x1040
  for (size_t i = 212; i < 256; ++i) CHECK(buffer[i] == 0);
  CHECK(buffer[256] == (0 ^ 0x5A) && buffer[256 + 0x1FFF] == static_cast<uint8_t>(0x1FFF ^ 0x5A));
  const size_t sig = 192 + 0x1000 + 64;
  CHECK(buffer[sig] == 0xF0 && buffer[sig + 15] == 0xFF);
  // Refusals: a buffer too small for the firmware or the sigval, a length that puts the sigval past the end.
  CHECK(!write_vce1_buffer(parsed, ByteView(buffer.data(), 256 + 0x1FFF)));
  Vce1Image far = parsed;
  far.length = 0xFFFFFFF0;
  CHECK(!write_vce1_buffer(far, ByteView(buffer.data(), buffer.size())));
}

}  // namespace

int main() {
  test_header();
  test_load();
  test_versions();
  test_uvd31_key();
  test_vce1();
  if (g_failed == 0) printf("AmdVideoFirmwareTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
