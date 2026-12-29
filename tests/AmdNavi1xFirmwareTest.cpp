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

// Host test of the Navi 1x firmware set (Navi1x.md section 8, FirmwarePspSmu.md 8.2/8.3/8.6.1, Navi1x.RlcAutoload.md 5): which images each
// chip, load path and function needs; reading them by their linux-firmware names (the "wks" CP names on Navi 14) from a memory source;
// missing and broken images named in failed(); the RLC v2.1 header with the Navi 10 list layout of the companion (CNTL 25344/592, GPM
// 25936/1536, SRM 27472/16480 after 25088 bytes of microcode at 256), v2.0 without lists, every truncated prefix and every bit flip of the
// RLC header; the versions and the version rules of section 8; the LOAD_IP_FW image list in microcode-ID order (bare metal and VF), MEC
// without its jump table, the lists padded to a page; the firmware-buffer layout and copy.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "DmaArena.hpp"

using namespace hardware::amd_navi1x;
namespace fw = hardware::amd_fw;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 2) b.resize(at + 2, 0);
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}

// A file: the 32-byte common header, `ext` dwords after it, the payload at 256, then `tail`.
Bytes make_file(uint16_t major, uint16_t minor, uint32_t version, const std::vector<uint32_t>& ext, size_t payload_bytes, uint8_t fill,
                const Bytes& tail = {}) {
  Bytes b(256 + payload_bytes, fill);
  for (size_t i = 0; i < 256; ++i) b[i] = 0;
  put32(b, 4, static_cast<uint32_t>(32 + 4 * ext.size()));
  put16(b, 8, major);
  put16(b, 10, minor);
  put16(b, 12, 10);
  put16(b, 14, 1);
  put32(b, 16, version);
  put32(b, 20, static_cast<uint32_t>(payload_bytes));
  put32(b, 24, 256);
  for (size_t i = 0; i < ext.size(); ++i) put32(b, 32 + 4 * i, ext[i]);
  b.insert(b.end(), tail.begin(), tail.end());
  put32(b, 0, static_cast<uint32_t>(b.size()));
  return b;
}

// CP v1: feature version, jt_offset, jt_size (dwords inside the payload).
Bytes cp_file(uint32_t version, uint32_t feature, uint32_t payload_bytes, uint32_t jt_offset, uint32_t jt_size, uint8_t fill) {
  return make_file(1, 0, version, {feature, jt_offset, jt_size}, payload_bytes, fill);
}

// RLC v2.1 with the Navi 10 layout of Navi1x.RlcAutoload.md 5.
Bytes rlc_file_v21(uint32_t srm_bytes = 16480) {
  Bytes tail(592 + 1536 + srm_bytes);
  for (size_t i = 0; i < tail.size(); ++i) tail[i] = static_cast<uint8_t>(i < 592 ? 0xC1 : i < 592 + 1536 ? 0xC2 : 0xC3);
  std::vector<uint32_t> ext(31, 0);
  ext[0] = 7;                    // feature version
  ext[6] = 95; ext[7] = 96; ext[8] = 182; ext[9] = 203;   // restore-list size, format start, separate start, starting offsets
  ext[19] = 0x11; ext[20] = 0x12; ext[21] = 592; ext[22] = 25344;     // CNTL
  ext[23] = 0x21; ext[24] = 0x22; ext[25] = 1536; ext[26] = 25936;    // GPM
  ext[27] = 0x31; ext[28] = 0x32; ext[29] = srm_bytes; ext[30] = 27472;   // SRM
  return make_file(2, 1, 0x80, ext, 25088, 0xAA, tail);
}

Bytes rlc_file_v20() {
  std::vector<uint32_t> ext(18, 0);
  ext[0] = 3;
  return make_file(2, 0, 0xD, ext, 4096, 0xAB);
}

Bytes common_file(uint32_t version, size_t bytes, uint8_t fill) { return make_file(1, 0, version, {0, 0, 0, 0}, bytes, fill); }

// A PSP v1.1 container: sOS at payload offset 0x100 (system driver before it), TOC, KDB.
Bytes sos_file() {
  return make_file(1, 1, 0x00210000, {5, 0x00210017, 0x100, 0x200, 1, 0x300, 0x100, 2, 0x400, 0x40}, 0x500, 0x5A);
}

struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> bytes;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const std::string& name, Bytes b) {
    names.push_back(name);
    bytes.push_back(std::move(b));
  }
  void erase(const std::string& name) {
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i] == name) {
        names.erase(names.begin() + i);
        bytes.erase(bytes.begin() + i);
        return;
      }
    }
  }
  Bytes* find(const std::string& name) {
    for (size_t i = 0; i < names.size(); ++i) if (names[i] == name) return &bytes[i];
    return nullptr;
  }
  MemoryFirmwareSource source() {
    images.clear();
    for (size_t i = 0; i < names.size(); ++i) {
      images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(bytes[i].data(), bytes[i].size())});
    }
    return MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
};

// Every image of a discrete chip, named with `prefix` and `cp_suffix` ("" or "_wks").
Files discrete_files(const std::string& prefix, const std::string& cp_suffix) {
  Files f;
  const std::string p = "amdgpu/" + prefix;
  f.add(p + "_sos.bin", sos_file());
  f.add(p + "_asd.bin", common_file(0x21000088, 0x800, 0xA5));
  f.add(p + "_smc.bin", make_file(2, 0, 0x002A3B00, {0x20000, 0, 0}, 0x3000, 0x5C));
  f.add(p + "_pfp" + cp_suffix + ".bin", cp_file(0x8A, 33, 0x2000, 0x700, 0x40, 0x11));
  f.add(p + "_me" + cp_suffix + ".bin", cp_file(0x5C, 32, 0x2000, 0x700, 0x40, 0x22));
  f.add(p + "_ce" + cp_suffix + ".bin", cp_file(0x25, 30, 0x1000, 0x300, 0x40, 0x33));
  f.add(p + "_mec" + cp_suffix + ".bin", cp_file(0x91, 34, 0x3000, 0xB00, 0x100, 0x44));   // jump table: the last 1 KiB
  f.add(p + "_mec2" + cp_suffix + ".bin", cp_file(0x91, 34, 0x3000, 0xB00, 0x100, 0x45));
  f.add(p + "_rlc.bin", rlc_file_v21());
  f.add(p + "_sdma.bin", common_file(0x23, 0x1800, 0x66));
  f.add(p + "_sdma1.bin", common_file(0x24, 0x1800, 0x67));
  f.add(p + "_vcn.bin", common_file(0x0210E000, 0x4000, 0x77));
  f.add(p + "_ta.bin", make_file(1, 0, 0, {1, 0, 0x10, 2, 0x10, 0x10, 3, 0, 0x10, 4, 0x10, 0x10, 5, 0x20, 0x10}, 0x40, 0x7A));
  return f;
}

FirmwareRequest request(Chip chip, uint16_t device, uint8_t revision = 0xC1, bool vf = false) {
  FirmwareRequest r;
  r.chip = &chip_info(chip);
  r.device = device;
  r.pci_revision = revision;
  r.virtual_function = vf;
  return r;
}

void test_needs() {
  const FirmwareRequest n10 = request(Chip::kNavi10, 0x731F);
  CHECK(image_need(n10, Image::kSos) == ImageNeed::kRequired && image_need(n10, Image::kAsd) == ImageNeed::kRequired);
  CHECK(image_need(n10, Image::kSmc) == ImageNeed::kRequired && image_need(n10, Image::kRlc) == ImageNeed::kRequired);
  CHECK(image_need(n10, Image::kMec2) == ImageNeed::kOptional && image_need(n10, Image::kTa) == ImageNeed::kOptional);
  CHECK(image_need(n10, Image::kVcn) == ImageNeed::kOptional && image_need(n10, Image::kCap) == ImageNeed::kNone);
  CHECK(image_need(n10, Image::kDmcu) == ImageNeed::kNone && image_need(n10, Image::kGpuInfo) == ImageNeed::kNone);
  // A Navi 12 VF: no RLC, SMC, sOS, ASD or TA of its own; the capability table when there is one.
  const FirmwareRequest vf = request(Chip::kNavi12, 0x7360, 0xC1, true);
  CHECK(image_need(vf, Image::kRlc) == ImageNeed::kNone && image_need(vf, Image::kSmc) == ImageNeed::kNone);
  CHECK(image_need(vf, Image::kSos) == ImageNeed::kNone && image_need(vf, Image::kAsd) == ImageNeed::kNone);
  CHECK(image_need(vf, Image::kCap) == ImageNeed::kOptional && image_need(vf, Image::kPfp) == ImageNeed::kRequired);
  // Cyan Skillfish: direct (0x13F9) and PSP ("2", 0x13FE) paths; neither has PSP, SMC or VCN images.
  CHECK(load_path(0x13F9) == LoadPath::kDirect && load_path(0x13FE) == LoadPath::kPsp && load_path(0x731F) == LoadPath::kPsp);
  for (uint16_t device : {uint16_t{0x13F9}, uint16_t{0x13FE}}) {
    const FirmwareRequest cs = request(Chip::kCyanSkillfish, device);
    CHECK(image_need(cs, Image::kSos) == ImageNeed::kNone && image_need(cs, Image::kSmc) == ImageNeed::kNone);
    CHECK(image_need(cs, Image::kVcn) == ImageNeed::kNone && image_need(cs, Image::kRlc) == ImageNeed::kRequired);
    CHECK(image_need(cs, Image::kSdma1) == ImageNeed::kRequired && image_need(cs, Image::kMec2) == ImageNeed::kOptional);
  }
  CHECK(image_need(FirmwareRequest{}, Image::kPfp) == ImageNeed::kNone);
}

void test_read_navi10() {
  drivertest::DmaArena heap(8ull << 20);
  Files f = discrete_files("navi10", "");
  MemoryFirmwareSource source = f.source();
  AmdNavi1xFirmware firmware(heap);
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kOk);
  CHECK(firmware.path() == LoadPath::kPsp);
  for (Image i : {Image::kSos, Image::kAsd, Image::kSmc, Image::kPfp, Image::kMe, Image::kCe, Image::kMec, Image::kMec2, Image::kRlc,
                  Image::kSdma, Image::kSdma1, Image::kVcn, Image::kTa}) {
    CHECK(firmware.present(i));
  }
  CHECK(!firmware.present(Image::kCap) && !firmware.present(Image::kDmcu));
  const CpFirmware cp = firmware.cp_firmware();
  CHECK(cp.me == 0x5C && cp.me_feature == 32 && cp.pfp == 0x8A && cp.pfp_feature == 33 && cp.mec == 0x91 && cp.mec_feature == 34);
  CHECK(write_wait_combined(cp) && firmware.predication32());
  const FirmwareVersions v = firmware.versions();
  CHECK(v.ce == 0x25 && v.ce_feature == 30 && v.rlc == 0x80 && v.rlc_feature == 7 && v.rlc_srlc == 0x11 && v.rlc_srlg == 0x21);
  CHECK(v.rlc_srls == 0x31 && v.sdma == 0x23 && v.sdma1 == 0x24 && v.smc == 0x002A3B00 && v.vcn == 0x0210E000 && v.sos == 0x00210017);
  CHECK(v.asd == 0x21000088 && v.mec2 == 0x91);
  CHECK(firmware.sos().image(fw::PspImage::Sos).bytes.size() == 0x200 && firmware.sos().image(fw::PspImage::Toc).bytes.size() == 0x100);
  CHECK(firmware.sdma_code(1).size() == 0x1800 && firmware.sdma_code(1)[0] == 0x67 && firmware.smc().payload.size() == 0x3000);
  CHECK(firmware.asd().size() == 0x800 && firmware.vcn().size() == 0x4000);
  // ME feature 31: no 32-bit predication; the combined write-then-wait needs feature 27 on all three.
  f.find("amdgpu/navi10_me.bin")->assign(1, 0);
  *f.find("amdgpu/navi10_me.bin") = cp_file(0x5C, 26, 0x2000, 0x700, 0x40, 0x22);
  source = f.source();
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kOk);
  CHECK(!firmware.predication32() && !write_wait_combined(firmware.cp_firmware()));
}

void test_missing_and_optional() {
  drivertest::DmaArena heap(8ull << 20);
  AmdNavi1xFirmware firmware(heap);
  CHECK(firmware.read(nullptr, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kNoSource);
  // Optional images may be missing.
  Files f = discrete_files("navi10", "");
  f.erase("amdgpu/navi10_mec2.bin");
  f.erase("amdgpu/navi10_vcn.bin");
  f.erase("amdgpu/navi10_ta.bin");
  MemoryFirmwareSource source = f.source();
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kOk && !firmware.present(Image::kMec2));
  // A required one may not: its name is kept.
  for (const char* name : {"amdgpu/navi10_sos.bin", "amdgpu/navi10_smc.bin", "amdgpu/navi10_rlc.bin", "amdgpu/navi10_sdma1.bin",
                           "amdgpu/navi10_mec.bin", "amdgpu/navi10_asd.bin"}) {
    Files g = discrete_files("navi10", "");
    g.erase(name);
    MemoryFirmwareSource s = g.source();
    CHECK(firmware.read(&s, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kMissing);
    CHECK(firmware.failed().view() == StringView(name, strlen(name)));
  }
}

void test_wks_names() {
  drivertest::DmaArena heap(8ull << 20);
  AmdNavi1xFirmware firmware(heap);
  Files wks = discrete_files("navi14", "_wks");
  MemoryFirmwareSource source = wks.source();
  CHECK(firmware.read(&source, request(Chip::kNavi14, 0x7341, 0xC1)) == FirmwareStatus::kOk);
  // Device 0x7340 with a PCI revision other than 0: the plain names, which this set lacks.
  CHECK(firmware.read(&source, request(Chip::kNavi14, 0x7340, 0xC5)) == FirmwareStatus::kMissing);
  CHECK(firmware.failed().view() == StringView("amdgpu/navi14_pfp.bin"));
  Files plain = discrete_files("navi14", "");
  source = plain.source();
  CHECK(firmware.read(&source, request(Chip::kNavi14, 0x7340, 0xC5)) == FirmwareStatus::kOk);
}

void test_bad_images() {
  drivertest::DmaArena heap(8ull << 20);
  AmdNavi1xFirmware firmware(heap);
  for (const char* name : {"amdgpu/navi10_pfp.bin", "amdgpu/navi10_rlc.bin", "amdgpu/navi10_sos.bin", "amdgpu/navi10_smc.bin",
                           "amdgpu/navi10_sdma.bin", "amdgpu/navi10_mec2.bin", "amdgpu/navi10_vcn.bin", "amdgpu/navi10_ta.bin"}) {
    Files f = discrete_files("navi10", "");
    Bytes* b = f.find(name);
    put32(*b, 0, static_cast<uint32_t>(b->size() + 4));   // size_bytes does not match the file
    MemoryFirmwareSource source = f.source();
    CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kBadImage);
    CHECK(firmware.failed().view() == StringView(name, strlen(name)));
  }
  // A MEC whose jump table is its whole payload has no code.
  Files f = discrete_files("navi10", "");
  *f.find("amdgpu/navi10_mec.bin") = cp_file(0x91, 34, 0x400, 0, 0x100, 0x44);
  MemoryFirmwareSource source = f.source();
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kBadImage);
  // A CP image of header version 2 on this family.
  f = discrete_files("navi10", "");
  *f.find("amdgpu/navi10_ce.bin") = make_file(2, 0, 1, {0, 0, 0, 0, 0, 0, 0}, 0x100, 1);
  source = f.source();
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kBadImage);
}

void test_rlc_parser() {
  const Bytes v21 = rlc_file_v21();
  RlcImage rlc;
  CHECK(parse_rlc(ConstByteView(v21.data(), v21.size()), &rlc) == fw::HeaderError::None);
  CHECK(rlc.ucode.size() == 25088 && rlc.ucode.data() == v21.data() + 256 && rlc.feature_version == 7);
  CHECK(rlc.restore_list_size == 95 && rlc.format_start == 96 && rlc.separate_start == 182 && rlc.starting_offsets == 203);
  CHECK(rlc.cntl.bytes.data() == v21.data() + 25344 && rlc.cntl.bytes.size() == 592 && rlc.cntl.version == 0x11 && rlc.cntl.feature == 0x12);
  CHECK(rlc.gpm.bytes.data() == v21.data() + 25936 && rlc.gpm.bytes.size() == 1536 && rlc.gpm.bytes[0] == 0xC2);
  CHECK(rlc.srm.bytes.data() == v21.data() + 27472 && rlc.srm.bytes.size() == 16480 && rlc.srm.bytes[16479] == 0xC3);
  const Bytes v20 = rlc_file_v20();
  CHECK(parse_rlc(ConstByteView(v20.data(), v20.size()), &rlc) == fw::HeaderError::None);
  CHECK(rlc.ucode.size() == 4096 && rlc.cntl.bytes.empty() && rlc.gpm.bytes.empty() && rlc.srm.bytes.empty() && rlc.feature_version == 3);
  // Versions 1.x, 2.2 and 3.0 are not this family's.
  for (uint32_t version : {0x00010000u, 0x00020002u, 0x00030000u}) {
    Bytes b = v21;
    put16(b, 8, version >> 16);
    put16(b, 10, version & 0xFFFF);
    CHECK(parse_rlc(ConstByteView(b.data(), b.size()), &rlc) == fw::HeaderError::BadVersion);
  }
  // A list that leaves the file; a header shorter than its fields.
  Bytes b = v21;
  put32(b, 32 + 30 * 4, static_cast<uint32_t>(b.size() - 100));
  CHECK(parse_rlc(ConstByteView(b.data(), b.size()), &rlc) == fw::HeaderError::BadOffset);
  b = v21;
  put32(b, 4, 100);
  CHECK(parse_rlc(ConstByteView(b.data(), b.size()), &rlc) == fw::HeaderError::Truncated);
  // Every truncated prefix fails; the parser never reads outside (ASan).
  uint32_t accepted = 0;
  for (size_t n = 0; n < v21.size(); n += (n < 512 ? 1 : 97)) {
    accepted += parse_rlc(ConstByteView(v21.data(), n), &rlc) == fw::HeaderError::None;
  }
  CHECK(accepted == 0);
  // Every single-bit flip of the header: whatever is accepted still lies inside the file.
  for (size_t bit = 0; bit < 256 * 8; ++bit) {
    Bytes flipped = v21;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    RlcImage out;
    if (parse_rlc(ConstByteView(flipped.data(), flipped.size()), &out) != fw::HeaderError::None) continue;
    const uint8_t* lo = flipped.data();
    const uint8_t* hi = flipped.data() + flipped.size();
    for (const ConstByteView* view : {&out.ucode, &out.cntl.bytes, &out.gpm.bytes, &out.srm.bytes}) {
      CHECK(view->empty() || (view->data() >= lo && view->data() + view->size() <= hi));
    }
  }
}

void test_psp_images() {
  drivertest::DmaArena heap(8ull << 20);
  AmdNavi1xFirmware firmware(heap);
  Files f = discrete_files("navi10", "");
  MemoryFirmwareSource source = f.source();
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kOk);
  PspImage images[kMaxPspImages];
  const uint32_t count = psp_images(firmware, false, ArrayView<PspImage>(images, kMaxPspImages));
  const fw::UcodeId expected[] = {fw::UcodeId::Sdma0, fw::UcodeId::Sdma1, fw::UcodeId::CpCe, fw::UcodeId::CpPfp, fw::UcodeId::CpMe,
                                  fw::UcodeId::CpMec1, fw::UcodeId::CpMec2, fw::UcodeId::RlcRestoreListCntl,
                                  fw::UcodeId::RlcRestoreListGpmMem, fw::UcodeId::RlcRestoreListSrmMem, fw::UcodeId::RlcG,
                                  fw::UcodeId::Smc, fw::UcodeId::Vcn};
  CHECK(count == 13);
  for (uint32_t i = 0; i < count && i < 13; ++i) CHECK(images[i].id == expected[i]);
  for (uint32_t i = 1; i < count; ++i) CHECK(static_cast<uint32_t>(images[i].id) > static_cast<uint32_t>(images[i - 1].id));
  CHECK(images[2].bytes.size() == 0x1000 && images[2].load_bytes == 0x1000);   // CE whole
  CHECK(images[5].bytes.size() == 0x3000 - 0x400 && images[5].load_bytes == 0x2C00 && images[5].bytes[0] == 0x44);   // MEC without the table
  CHECK(images[7].bytes.size() == 592 && images[7].load_bytes == 4096);          // CNTL padded to a page
  CHECK(images[8].load_bytes == 4096 && images[9].bytes.size() == 16480 && images[9].load_bytes == 20480);
  CHECK(images[10].bytes.size() == 25088 && images[11].bytes.size() == 0x3000 && images[12].bytes.size() == 0x4000);
  // Too small an output: refused.
  CHECK(psp_images(firmware, false, ArrayView<PspImage>(images, 5)) == 0);
  // Layout: 4 KiB aligned, in order; the copy lands at the offsets.
  uint32_t offsets[kMaxPspImages] = {};
  uint32_t total = 0;
  CHECK(layout_psp_images(ArrayView<const PspImage>(images, count), ArrayView<uint32_t>(offsets, kMaxPspImages), &total));
  CHECK(offsets[0] == 0 && offsets[1] == 0x2000 && offsets[2] == 0x4000);
  for (uint32_t i = 1; i < count; ++i) CHECK(offsets[i] % 4096 == 0 && offsets[i] >= offsets[i - 1] + images[i - 1].load_bytes);
  CHECK(total % 4096 == 0 && total >= offsets[count - 1] + images[count - 1].load_bytes);
  std::vector<uint8_t> buffer(total, 0);
  CHECK(fill_psp_buffer(ArrayView<const PspImage>(images, count), ArrayView<const uint32_t>(offsets, count), ByteView(buffer.data(), total)));
  CHECK(buffer[offsets[0]] == 0x66 && buffer[offsets[1]] == 0x67 && buffer[offsets[5]] == 0x44 && buffer[offsets[7]] == 0xC1);
  CHECK(buffer[offsets[7] + 592] == 0);   // the padding stays zero
  CHECK(!fill_psp_buffer(ArrayView<const PspImage>(images, count), ArrayView<const uint32_t>(offsets, count), ByteView(buffer.data(), total - 4096)));
  CHECK(!layout_psp_images(ArrayView<const PspImage>(images, count), ArrayView<uint32_t>(offsets, 3), &total));
}

void test_psp_images_vf() {
  drivertest::DmaArena heap(8ull << 20);
  AmdNavi1xFirmware firmware(heap);
  Files f = discrete_files("navi12", "");
  f.add("amdgpu/navi12_cap.bin", common_file(0x5, 0x200, 0xCA));
  MemoryFirmwareSource source = f.source();
  CHECK(firmware.read(&source, request(Chip::kNavi12, 0x7360, 0xC1, true)) == FirmwareStatus::kOk);
  CHECK(!firmware.present(Image::kRlc) && !firmware.present(Image::kSmc) && firmware.present(Image::kCap));
  PspImage images[kMaxPspImages];
  const uint32_t count = psp_images(firmware, true, ArrayView<PspImage>(images, kMaxPspImages));
  CHECK(count == 9 && images[0].id == fw::UcodeId::Cap && images[0].bytes.size() == 0x200);
  for (uint32_t i = 0; i < count; ++i) {
    CHECK(images[i].id != fw::UcodeId::RlcG && images[i].id != fw::UcodeId::Smc && images[i].id != fw::UcodeId::RlcRestoreListCntl);
  }
  // Without the SDMA images nothing can be listed.
  AmdNavi1xFirmware empty(heap);
  CHECK(psp_images(empty, false, ArrayView<PspImage>(images, kMaxPspImages)) == 0);
}

void test_cyan_skillfish_direct() {
  drivertest::DmaArena heap(8ull << 20);
  AmdNavi1xFirmware firmware(heap);
  Files f;
  f.add("amdgpu/cyan_skillfish2_pfp.bin", cp_file(0x10, 27, 0x1000, 0x300, 0x40, 1));
  f.add("amdgpu/cyan_skillfish2_me.bin", cp_file(0x11, 27, 0x1000, 0x300, 0x40, 2));
  f.add("amdgpu/cyan_skillfish2_ce.bin", cp_file(0x12, 27, 0x1000, 0x300, 0x40, 3));
  f.add("amdgpu/cyan_skillfish2_mec.bin", cp_file(0x13, 27, 0x2000, 0x700, 0x40, 4));
  f.add("amdgpu/cyan_skillfish2_rlc.bin", rlc_file_v20());
  f.add("amdgpu/cyan_skillfish2_sdma.bin", common_file(0x14, 0x800, 5));
  f.add("amdgpu/cyan_skillfish2_sdma1.bin", common_file(0x15, 0x800, 6));
  MemoryFirmwareSource source = f.source();
  CHECK(firmware.read(&source, request(Chip::kCyanSkillfish, 0x13F9)) == FirmwareStatus::kOk);
  CHECK(firmware.path() == LoadPath::kDirect && firmware.rlc().srm.bytes.empty() && firmware.cp(Image::kMec).jt_size == 0x40);
  CHECK(firmware.cp(Image::kMec).jump_table.size() == 0x100 && !firmware.present(Image::kMec2));
  // Cyan Skillfish 2 takes the PSP path with the same images and no sOS (none ships).
  CHECK(firmware.read(&source, request(Chip::kCyanSkillfish, 0x13FE)) == FirmwareStatus::kOk && firmware.path() == LoadPath::kPsp);
  CHECK(!firmware.present(Image::kSos));
}

}  // namespace

int main() {
  test_needs();
  test_read_navi10();
  test_missing_and_optional();
  test_wks_names();
  test_bad_images();
  test_rlc_parser();
  test_psp_images();
  test_psp_images_vf();
  test_cyan_skillfish_direct();
  if (g_failed != 0) {
    printf("AmdNavi1xFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xFirmwareTest: all passed\n");
  return 0;
}
