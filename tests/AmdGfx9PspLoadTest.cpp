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

// Host test of the GFX9 PSP image plan (F3; Vega.md 8.1, 8.2; FirmwarePspSmu.md 7.2 step 10, 8.3, 8.6.1): the files of 8.1 parsed from
// real header layouts, which part of each becomes which microcode ID on Vega 10 (bare metal and VF), Arcturus, Raven and Aldebaran, the
// 4 KiB placement and the shared SDMA image, the copy into the firmware buffer, every missing-file and bad-part refusal, truncation of
// every file at every length and bit flips in every header byte, the loader options per chip, the MP0 versions FirmwarePspSmu knows,
// and an end-to-end load of a Vega 20 (MP0 11.0.2) through amd_fw::AmdFwPspLoader with the FirmwarePspSmu unit's PSP model
// (tests/FakeAmdFwPsp.hpp, read only): every LOAD_IP_FW in microcode-ID order with the firmware type of the common map, each body
// pointing at the image's copy in the firmware buffer.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PspLoad.hpp"

using namespace hardware::amd_gfx9;
namespace amd_fw = hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

struct File {
  std::vector<uint8_t> b;
  void put32(size_t at, uint32_t v) {
    if (b.size() < at + 4) b.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void put16(size_t at, uint16_t v) {
    if (b.size() < at + 2) b.resize(at + 2, 0);
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
  }
  // The common header of FirmwarePspSmu.md 8.2; the file size is fixed by finish().
  void common(uint32_t header_bytes, uint16_t major, uint16_t minor, uint32_t version, uint32_t ucode_bytes, uint32_t ucode_offset) {
    put32(4, header_bytes);
    put16(8, major);
    put16(10, minor);
    put32(16, version);
    put32(20, ucode_bytes);
    put32(24, ucode_offset);
  }
  // Payload bytes: value (index & 0xFF) ^ tag, so every part is recognisable.
  void payload(uint32_t offset, uint32_t bytes, uint8_t tag) {
    if (b.size() < offset + bytes) b.resize(offset + bytes, 0);
    for (uint32_t i = 0; i < bytes; ++i) b[offset + i] = static_cast<uint8_t>(i ^ tag);
  }
  void finish() { put32(0, static_cast<uint32_t>(b.size())); }
  ConstByteView view() const { return ConstByteView(b.data(), b.size()); }
};

constexpr uint32_t kPayloadOffset = 256;

// A gfx v1.0 file: `words` payload dwords with a jump table of jt_size dwords at jt_offset.
File gfx_file(uint32_t words, uint32_t jt_offset, uint32_t jt_size, uint8_t tag, uint32_t version = 0x1A6, uint32_t feature = 46) {
  File f;
  f.common(44, 1, 0, version, words * 4, kPayloadOffset);
  f.put32(32, feature);
  f.put32(36, jt_offset);
  f.put32(40, jt_size);
  f.payload(kPayloadOffset, words * 4, tag);
  f.finish();
  return f;
}

// An RLC v2.1 file with the three restore-list images (or a v2.0 file when `lists` is false).
File rlc_file(bool lists) {
  File f;
  const uint32_t header = lists ? 156 : 104;
  f.common(header, 2, lists ? 1 : 0, 531, 0x2000, 0x400);
  f.put32(32, 1);                  // feature
  f.put32(56, 0x40);               // reg_restore_list_size
  f.put32(60, 0x41);               // reg_list_format_start
  f.put32(68, 0x42);               // starting_offsets_start
  f.put32(72, 8);                  // format bytes
  f.put32(76, 0x300);              // format offset
  f.put32(80, 8);                  // list bytes
  f.put32(84, 0x340);              // list offset
  if (lists) {
    f.put32(104, 0);               // direct length
    const uint32_t sizes[3] = {0x80, 0x180, 0x100}, offsets[3] = {0x2400, 0x2480, 0x2600};
    for (uint32_t k = 0; k < 3; ++k) {
      f.put32(108 + 16 * k, 0x10 + k);
      f.put32(112 + 16 * k, 1);
      f.put32(116 + 16 * k, sizes[k]);
      f.put32(120 + 16 * k, offsets[k]);
      f.payload(offsets[k], sizes[k], static_cast<uint8_t>(0xA0 + k));
    }
  }
  f.payload(0x300, 8, 0x55);
  f.payload(0x340, 8, 0x56);
  f.payload(0x400, 0x2000, 0x61);
  f.finish();
  return f;
}

File plain_file(uint16_t major, uint32_t header, uint32_t bytes, uint8_t tag, uint32_t version) {
  File f;
  f.common(header, major, 0, version, bytes, kPayloadOffset);
  f.payload(kPayloadOffset, bytes, tag);
  f.finish();
  return f;
}

struct Files {
  File pfp = gfx_file(0x800, 0x7C0, 0x40, 0x11, 0xB7);
  File me = gfx_file(0x900, 0x8C0, 0x40, 0x21, 0x9C);
  File ce = gfx_file(0x600, 0x5C0, 0x40, 0x31, 0x50);
  File mec = gfx_file(0x4000, 0x3E00, 0x200, 0x41, 0x1A5);
  File mec2 = gfx_file(0x3000, 0x2F00, 0x100, 0x51, 0x1A5);
  File rlc = rlc_file(true);
  File sdma0 = plain_file(1, 48, 0x3000, 0x71, 430);
  File sdma1 = plain_file(1, 48, 0x2800, 0x72, 431);
  File smc = plain_file(1, 36, 0x30000, 0x81, 0x2B3200);
  File cap = plain_file(1, 48, 0x1800, 0x91, 7);
  Gfx9FirmwareFiles views() const {
    Gfx9FirmwareFiles v;
    v.pfp = pfp.view();
    v.me = me.view();
    v.ce = ce.view();
    v.mec = mec.view();
    v.mec2 = mec2.view();
    v.rlc = rlc.view();
    v.sdma[0] = sdma0.view();
    v.sdma[1] = sdma1.view();
    v.smc = smc.view();
    v.cap = cap.view();
    return v;
  }
};

// `view` is the part [offset, offset + bytes) of `file`.
bool is_part(ConstByteView view, const File& file, uint32_t offset, uint32_t bytes) {
  return view.size() == bytes && offset + bytes <= file.b.size() && memcmp(view.data(), file.b.data() + offset, bytes) == 0;
}

void test_vega10_bare_metal() {
  Files files;
  Gfx9Firmware fw;
  CHECK(parse_firmware(Chip::kVega10, files.views(), false, &fw) == PspPlanError::kNone);
  CHECK(fw.has_graphics && fw.has_mec2 && fw.sdma_files == 2 && fw.sdma_version[1] == 431 && fw.cap.empty() && !fw.smc.empty());
  CHECK(fw.versions().mec == 0x1A5 && fw.versions().pfp == 0xB7 && fw.versions().rlc == 531 && fw.versions().rlc_v2_1);
  PspPlan plan;
  CHECK(plan_psp_images(Chip::kVega10, fw, &plan) == PspPlanError::kNone);
  const UcodeId want[] = {UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::CpCe, UcodeId::CpPfp, UcodeId::CpMe, UcodeId::CpMec1, UcodeId::CpMec1Jt,
                          UcodeId::CpMec2, UcodeId::CpMec2Jt, UcodeId::RlcRestoreListCntl, UcodeId::RlcRestoreListGpmMem,
                          UcodeId::RlcRestoreListSrmMem, UcodeId::RlcG, UcodeId::Smc};
  CHECK(plan.count == sizeof(want) / sizeof(want[0]));
  for (const UcodeId id : want) CHECK(plan.find(id) != nullptr);
  CHECK(plan.find(UcodeId::Cap) == nullptr && plan.find(UcodeId::Sdma2) == nullptr);
  // CE / PFP / ME: the payload without the jump table; MEC: the code before it, then the table.
  CHECK(is_part(plan.find(UcodeId::CpCe)->bytes, files.ce, kPayloadOffset, (0x600 - 0x40) * 4));
  CHECK(is_part(plan.find(UcodeId::CpPfp)->bytes, files.pfp, kPayloadOffset, (0x800 - 0x40) * 4));
  CHECK(is_part(plan.find(UcodeId::CpMe)->bytes, files.me, kPayloadOffset, (0x900 - 0x40) * 4));
  CHECK(is_part(plan.find(UcodeId::CpMec1)->bytes, files.mec, kPayloadOffset, 0x3E00 * 4));
  CHECK(is_part(plan.find(UcodeId::CpMec1Jt)->bytes, files.mec, kPayloadOffset + 0x3E00 * 4, 0x200 * 4));
  CHECK(is_part(plan.find(UcodeId::CpMec2)->bytes, files.mec2, kPayloadOffset, 0x2F00 * 4));
  CHECK(is_part(plan.find(UcodeId::CpMec2Jt)->bytes, files.mec2, kPayloadOffset + 0x2F00 * 4, 0x100 * 4));
  CHECK(is_part(plan.find(UcodeId::RlcG)->bytes, files.rlc, 0x400, 0x2000));
  CHECK(is_part(plan.find(UcodeId::RlcRestoreListCntl)->bytes, files.rlc, 0x2400, 0x80));
  CHECK(is_part(plan.find(UcodeId::RlcRestoreListGpmMem)->bytes, files.rlc, 0x2480, 0x180));
  CHECK(is_part(plan.find(UcodeId::RlcRestoreListSrmMem)->bytes, files.rlc, 0x2600, 0x100));
  CHECK(is_part(plan.find(UcodeId::Sdma0)->bytes, files.sdma0, kPayloadOffset, 0x3000));
  CHECK(is_part(plan.find(UcodeId::Sdma1)->bytes, files.sdma1, kPayloadOffset, 0x2800));
  CHECK(is_part(plan.find(UcodeId::Smc)->bytes, files.smc, kPayloadOffset, 0x30000));
  // Every placement starts 4 KiB aligned, after the one before it, and is the size of its image.
  CHECK(plan.placements == plan.count);
  uint32_t end = 0;
  for (uint32_t i = 0; i < plan.placements; ++i) {
    CHECK(plan.placement[i].offset % 4096 == 0 && plan.placement[i].offset >= end);
    end = plan.placement[i].offset + plan.placement[i].bytes;
  }
  CHECK(plan.buffer_bytes % 4096 == 0 && plan.buffer_bytes >= end);

  // The copy: every image at its offset, the gaps zero.
  std::vector<uint8_t> buffer(plan.buffer_bytes, 0xEE);
  std::vector<amd_fw::PspUcode> list(plan.count);
  const uint64_t gpu = 0x0000'00F4'0010'0000ull;
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), gpu, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kNone);
  bool copied = true, zero_gaps = true;
  for (uint32_t i = 0; i < plan.count; ++i) {
    const amd_fw::FirmwareBufferLayout::Placement& place = plan.placement[plan.images[i].placement];
    copied &= list[i].id == plan.images[i].id && list[i].gpu_address == gpu + place.offset && list[i].size == plan.images[i].bytes.size();
    copied &= memcmp(buffer.data() + place.offset, plan.images[i].bytes.data(), plan.images[i].bytes.size()) == 0;
    const uint32_t next = i + 1 < plan.placements ? plan.placement[i + 1].offset : plan.buffer_bytes;
    for (uint32_t k = place.offset + place.bytes; k < next; ++k) zero_gaps &= buffer[k] == 0;
  }
  CHECK(copied && zero_gaps);
  // Too small a buffer or list.
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size() - 1), gpu, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kBufferTooSmall);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), gpu, ArrayView<amd_fw::PspUcode>(list.data(), list.size() - 1)) ==
        PspPlanError::kBufferTooSmall);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), ~uint64_t{0} - 100, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kLayout);
}

void test_vega10_vf() {
  Files files;
  Gfx9Firmware fw;
  CHECK(parse_firmware(Chip::kVega10, files.views(), true, &fw) == PspPlanError::kNone);
  PspPlan plan;
  CHECK(plan_psp_images(Chip::kVega10, fw, &plan) == PspPlanError::kNone);
  CHECK(plan.find(UcodeId::Smc) == nullptr && plan.find(UcodeId::Cap) != nullptr);
  CHECK(is_part(plan.find(UcodeId::Cap)->bytes, files.cap, kPayloadOffset, 0x1800));
  // A VF without its SMU file is fine (the host loads the SMU); without a CAP file too (it is optional).
  Gfx9FirmwareFiles v = files.views();
  v.smc = ConstByteView();
  v.cap = ConstByteView();
  CHECK(parse_firmware(Chip::kVega10, v, true, &fw) == PspPlanError::kNone);
  CHECK(plan_psp_images(Chip::kVega10, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::Cap) == nullptr);
  // Bare metal needs the SMU file.
  Firmware failed = Firmware::kGpuInfo;
  CHECK(parse_firmware(Chip::kVega10, v, false, &fw, &failed) == PspPlanError::kMissingImage && failed == Firmware::kSmc);
}

void test_arcturus() {
  Files files;
  Gfx9FirmwareFiles v = files.views();
  v.pfp = v.me = v.ce = ConstByteView();   // no graphics pipe, no CP gfx files
  Gfx9Firmware fw;
  CHECK(parse_firmware(Chip::kArcturus, v, false, &fw) == PspPlanError::kNone);
  CHECK(!fw.has_graphics && !fw.has_mec2 && fw.sdma_files == 1);
  PspPlan plan;
  CHECK(plan_psp_images(Chip::kArcturus, fw, &plan) == PspPlanError::kNone);
  CHECK(plan.find(UcodeId::CpCe) == nullptr && plan.find(UcodeId::CpPfp) == nullptr && plan.find(UcodeId::CpMec2) == nullptr);
  // Eight SDMA engine IDs, one placement of the one file.
  const PspImage* first = plan.find(UcodeId::Sdma0);
  CHECK(first != nullptr);
  const UcodeId sdma[8] = {UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::Sdma2, UcodeId::Sdma3,
                           UcodeId::Sdma4, UcodeId::Sdma5, UcodeId::Sdma6, UcodeId::Sdma7};
  for (const UcodeId id : sdma) {
    const PspImage* image = plan.find(id);
    CHECK(image != nullptr && first != nullptr && image->placement == first->placement && is_part(image->bytes, files.sdma0, kPayloadOffset, 0x3000));
  }
  CHECK(plan.placements + 7 == plan.count);
  CHECK(plan.find(UcodeId::Smc) != nullptr && plan.find(UcodeId::CpMec1Jt) != nullptr);
  // The list gives every SDMA engine the address of the one copy.
  std::vector<uint8_t> buffer(plan.buffer_bytes);
  std::vector<amd_fw::PspUcode> list(plan.count);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), 0x10000, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kNone);
  uint64_t sdma_address = 0;
  bool same = true;
  for (const amd_fw::PspUcode& u : list) {
    if (static_cast<uint32_t>(u.id) < static_cast<uint32_t>(UcodeId::Sdma0) || static_cast<uint32_t>(u.id) > static_cast<uint32_t>(UcodeId::Sdma7)) continue;
    if (sdma_address == 0) sdma_address = u.gpu_address;
    same &= u.gpu_address == sdma_address && u.size == 0x3000;
  }
  CHECK(same && sdma_address != 0);
}

void test_apus_and_aldebaran() {
  Files files;
  Gfx9FirmwareFiles v = files.views();
  v.smc = ConstByteView();   // APUs: the SMU is in the platform firmware
  v.sdma[1] = ConstByteView();
  Gfx9Firmware fw;
  CHECK(parse_firmware(Chip::kRaven, v, false, &fw) == PspPlanError::kNone && fw.smc.empty() && fw.has_mec2);
  PspPlan plan;
  CHECK(plan_psp_images(Chip::kRaven, fw, &plan) == PspPlanError::kNone);
  CHECK(plan.find(UcodeId::Sdma0) != nullptr && plan.find(UcodeId::Sdma1) == nullptr && plan.find(UcodeId::Smc) == nullptr);
  CHECK(plan.find(UcodeId::CpCe) != nullptr && plan.find(UcodeId::CpMec2) != nullptr);
  // GC 9.3.0 loads no separate MEC2 image even when the file is there.
  CHECK(parse_firmware(Chip::kGreenSardine, v, false, &fw) == PspPlanError::kNone && !fw.has_mec2);
  CHECK(plan_psp_images(Chip::kGreenSardine, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::CpMec2) == nullptr);
  // Aldebaran: compute only, five SDMA engines, no SMU image in 8.1, CAP under SR-IOV.
  v.pfp = v.me = v.ce = ConstByteView();
  CHECK(parse_firmware(Chip::kAldebaran, v, true, &fw) == PspPlanError::kNone);
  CHECK(plan_psp_images(Chip::kAldebaran, fw, &plan) == PspPlanError::kNone);
  CHECK(plan.find(UcodeId::Sdma4) != nullptr && plan.find(UcodeId::Sdma5) == nullptr && plan.find(UcodeId::Cap) != nullptr &&
        plan.find(UcodeId::Smc) == nullptr && plan.find(UcodeId::CpMec2) == nullptr);
  // Renoir: the files parse, but there is no PSP variant for MP0 12.0.0 to load them (G-PSP1200).
  v = files.views();
  v.smc = ConstByteView();
  CHECK(parse_firmware(Chip::kRenoir, v, false, &fw) == PspPlanError::kNone);
  CHECK(plan_psp_images(Chip::kRenoir, fw, &plan) == PspPlanError::kNoPsp && plan.count == 0);
  // An RLC v2.0 file has no restore lists; nor has a v2.1 file whose list sizes are 0.
  Files old;
  old.rlc = rlc_file(false);
  CHECK(parse_firmware(Chip::kVega10, old.views(), false, &fw) == PspPlanError::kNone);
  CHECK(plan_psp_images(Chip::kVega10, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::RlcRestoreListCntl) == nullptr &&
        plan.find(UcodeId::RlcG) != nullptr);
  old.rlc = rlc_file(true);
  old.rlc.put32(116 + 16, 0);   // GPM size 0
  CHECK(parse_firmware(Chip::kVega10, old.views(), false, &fw) == PspPlanError::kNone);
  CHECK(plan_psp_images(Chip::kVega10, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::RlcRestoreListCntl) == nullptr &&
        plan.find(UcodeId::RlcRestoreListSrmMem) == nullptr);
}

// The VCN 1.0 image of the Raven family (8.1 `_vcn`, 13.2): its payload is loaded by the PSP as UcodeId Vcn after the SMU slot; a bad
// file is not fatal (D59: the video engine stays off, the rest loads); the other chips do not load it here (their video engines are I1).
void test_vcn_image() {
  Files files;
  const File vcn = plain_file(1, 32, 0x20000, 0xB1, 0x01100000);
  Gfx9FirmwareFiles v = files.views();
  v.smc = ConstByteView();
  v.sdma[1] = ConstByteView();
  v.vcn = vcn.view();
  for (Chip chip : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2}) {
    CHECK(loads_vcn1(chip));
    Gfx9Firmware fw;
    CHECK(parse_firmware(chip, v, false, &fw) == PspPlanError::kNone);
    CHECK(!fw.vcn_bad && is_part(fw.vcn, vcn, kPayloadOffset, 0x20000));
    CHECK(fw.vcn_version == 0x01100000);
    PspPlan plan;
    CHECK(plan_psp_images(chip, fw, &plan) == PspPlanError::kNone);
    const PspImage* image = plan.find(UcodeId::Vcn);
    CHECK(image != nullptr && is_part(image->bytes, vcn, kPayloadOffset, 0x20000));
    // The loader's order is by UcodeId: VCN (0x3E) after every CP, RLC and SDMA image.
    CHECK(image != nullptr && image == &plan.images[plan.count - 1]);
  }
  // Without the file: no image, not bad (the video engine reports the missing image).
  {
    Gfx9FirmwareFiles none = v;
    none.vcn = ConstByteView();
    Gfx9Firmware fw;
    CHECK(parse_firmware(Chip::kRaven, none, false, &fw) == PspPlanError::kNone && fw.vcn.empty() && !fw.vcn_bad);
    PspPlan plan;
    CHECK(plan_psp_images(Chip::kRaven, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::Vcn) == nullptr);
  }
  // Every truncation of the file, and a payload that points past the end: vcn_bad, nothing else changes.
  for (size_t cut = 0; cut < 64; ++cut) {
    Gfx9FirmwareFiles t = v;
    t.vcn = ConstByteView(vcn.b.data(), cut == 0 ? 1 : cut);
    Gfx9Firmware fw;
    CHECK(parse_firmware(Chip::kRaven, t, false, &fw) == PspPlanError::kNone && fw.vcn.empty() && fw.vcn_bad);
    PspPlan plan;
    CHECK(plan_psp_images(Chip::kRaven, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::Vcn) == nullptr &&
          plan.find(UcodeId::CpMec1) != nullptr);
  }
  {
    File past = vcn;
    past.put32(20, 0x40000);   // ucode bytes beyond the file
    Gfx9FirmwareFiles t = v;
    t.vcn = past.view();
    Gfx9Firmware fw;
    CHECK(parse_firmware(Chip::kRaven, t, false, &fw) == PspPlanError::kNone && fw.vcn_bad);
    // A flipped bit in the payload offset that moves it out of the file.
    File flipped = vcn;
    flipped.put32(24, kPayloadOffset ^ 0x80000000u);
    t.vcn = flipped.view();
    CHECK(parse_firmware(Chip::kRaven, t, false, &fw) == PspPlanError::kNone && fw.vcn_bad);
  }
  // Vega 10 and Renoir ignore the file here.
  for (Chip chip : {Chip::kVega10, Chip::kRenoir, Chip::kArcturus}) {
    CHECK(!loads_vcn1(chip));
    Gfx9FirmwareFiles t = files.views();
    t.vcn = vcn.view();
    Gfx9Firmware fw;
    (void)parse_firmware(chip, t, false, &fw);
    CHECK(fw.vcn.empty() && !fw.vcn_bad);
  }
}

// The UVD 7 image of Vega 10/12/20 (8.1 `_uvd`, 13.2, VideoCodecs.md 7.4): its payload is loaded as UcodeId Uvd, and on Vega 20 again as
// Uvd1 for the second instance from the same placement; a bad file is not fatal (D61); the other chips do not load it.
void test_uvd_image() {
  Files files;
  const File uvd = plain_file(1, 32, 0x3F000, 0xC3, 0x01500001);
  for (Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kVega20}) {
    CHECK(loads_uvd7(chip));
    CHECK(uvd7_instances(chip) == (chip == Chip::kVega20 ? 2u : 1u));
    Gfx9FirmwareFiles v = files.views();
    v.uvd = uvd.view();
    Gfx9Firmware fw;
    CHECK(parse_firmware(chip, v, false, &fw) == PspPlanError::kNone);
    CHECK(!fw.uvd_bad && is_part(fw.uvd, uvd, kPayloadOffset, 0x3F000));
    CHECK(fw.uvd_version == 0x01500001);
    PspPlan plan;
    CHECK(plan_psp_images(chip, fw, &plan) == PspPlanError::kNone);
    const PspImage* image = plan.find(UcodeId::Uvd);
    CHECK(image != nullptr && is_part(image->bytes, uvd, kPayloadOffset, 0x3F000));
    const PspImage* second = plan.find(UcodeId::Uvd1);
    if (chip == Chip::kVega20) {
      CHECK(second != nullptr && image != nullptr && second->placement == image->placement && second->bytes.data() == image->bytes.data());
      CHECK(second != nullptr && second == &plan.images[plan.count - 1]);   // UVD1 (0x3C) last, after the SMC (0x39) and UVD (0x3B)
    } else {
      CHECK(second == nullptr);
      CHECK(image != nullptr && image == &plan.images[plan.count - 1]);
    }
    // The placement holds the image once: the buffer grew by one 4 KiB-rounded payload.
    Gfx9Firmware without = fw;
    without.uvd = ConstByteView();
    PspPlan smaller;
    CHECK(plan_psp_images(chip, without, &smaller) == PspPlanError::kNone);
    CHECK(plan.buffer_bytes - smaller.buffer_bytes == 0x3F000);
    CHECK(plan.count - smaller.count == uvd7_instances(chip));
  }
  // Every truncation and a payload past the end: uvd_bad, the rest still plans.
  for (size_t cut = 0; cut < 64; ++cut) {
    Gfx9FirmwareFiles t = files.views();
    t.uvd = ConstByteView(uvd.b.data(), cut == 0 ? 1 : cut);
    Gfx9Firmware fw;
    CHECK(parse_firmware(Chip::kVega20, t, false, &fw) == PspPlanError::kNone && fw.uvd.empty() && fw.uvd_bad);
    PspPlan plan;
    CHECK(plan_psp_images(Chip::kVega20, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::Uvd) == nullptr &&
          plan.find(UcodeId::Uvd1) == nullptr && plan.find(UcodeId::Smc) != nullptr);
  }
  {
    File past = uvd;
    past.put32(20, 0x80000);   // ucode bytes beyond the file
    Gfx9FirmwareFiles t = files.views();
    t.uvd = past.view();
    Gfx9Firmware fw;
    CHECK(parse_firmware(Chip::kVega10, t, false, &fw) == PspPlanError::kNone && fw.uvd_bad);
    File flipped = uvd;
    flipped.put32(24, kPayloadOffset ^ 0x40000000u);
    t.uvd = flipped.view();
    CHECK(parse_firmware(Chip::kVega10, t, false, &fw) == PspPlanError::kNone && fw.uvd_bad);
  }
  // No file: no image, not bad.
  {
    Gfx9Firmware fw;
    CHECK(parse_firmware(Chip::kVega10, files.views(), false, &fw) == PspPlanError::kNone && fw.uvd.empty() && !fw.uvd_bad);
  }
  // The VCN chips and the compute parts ignore the file.
  for (Chip chip : {Chip::kRaven, Chip::kArcturus, Chip::kAldebaran}) {
    CHECK(!loads_uvd7(chip) && uvd7_instances(chip) == 0);
    Gfx9FirmwareFiles t = files.views();
    t.uvd = uvd.view();
    Gfx9Firmware fw;
    (void)parse_firmware(chip, t, false, &fw);
    CHECK(fw.uvd.empty() && !fw.uvd_bad);
  }
}

void test_missing_and_bad() {
  Files files;
  struct Case {
    ConstByteView Gfx9FirmwareFiles::*file;
    Firmware name;
  };
  const Case required[] = {{&Gfx9FirmwareFiles::pfp, Firmware::kPfp}, {&Gfx9FirmwareFiles::me, Firmware::kMe},
                           {&Gfx9FirmwareFiles::ce, Firmware::kCe},   {&Gfx9FirmwareFiles::mec, Firmware::kMec},
                           {&Gfx9FirmwareFiles::rlc, Firmware::kRlc}, {&Gfx9FirmwareFiles::smc, Firmware::kSmc}};
  Gfx9Firmware fw;
  for (const Case& c : required) {
    Gfx9FirmwareFiles v = files.views();
    v.*c.file = ConstByteView();
    Firmware failed = Firmware::kGpuInfo;
    CHECK(parse_firmware(Chip::kVega20, v, false, &fw, &failed) == PspPlanError::kMissingImage && failed == c.name);
  }
  for (uint32_t k = 0; k < 2; ++k) {
    Gfx9FirmwareFiles v = files.views();
    v.sdma[k] = ConstByteView();
    Firmware failed = Firmware::kGpuInfo;
    CHECK(parse_firmware(Chip::kVega20, v, false, &fw, &failed) == PspPlanError::kMissingImage &&
          failed == (k == 0 ? Firmware::kSdma0 : Firmware::kSdma1));
  }
  // Missing MEC2 is fine (optional).
  Gfx9FirmwareFiles v = files.views();
  v.mec2 = ConstByteView();
  CHECK(parse_firmware(Chip::kVega20, v, false, &fw) == PspPlanError::kNone && !fw.has_mec2);

  // Parts that do not exist: a CP file that is all jump table, a MEC file whose table starts at 0.
  Files bad;
  bad.ce = gfx_file(0x40, 0, 0x40, 0x31);
  CHECK(parse_firmware(Chip::kVega20, bad.views(), false, &fw) == PspPlanError::kNone);
  PspPlan plan;
  CHECK(plan_psp_images(Chip::kVega20, fw, &plan) == PspPlanError::kBadImage);
  bad = Files();
  bad.mec = gfx_file(0x100, 0, 0x40, 0x41);
  CHECK(parse_firmware(Chip::kVega20, bad.views(), false, &fw) == PspPlanError::kNone);
  CHECK(plan_psp_images(Chip::kVega20, fw, &plan) == PspPlanError::kBadImage);
  // A MEC without a jump table gives no CP_MEC1_JT.
  bad = Files();
  bad.mec = gfx_file(0x100, 0x100, 0, 0x41);
  CHECK(parse_firmware(Chip::kVega20, bad.views(), false, &fw) == PspPlanError::kNone);
  CHECK(plan_psp_images(Chip::kVega20, fw, &plan) == PspPlanError::kNone && plan.find(UcodeId::CpMec1Jt) == nullptr);
  // An RLC restore list past the end of the file; an SDMA file with a v2 header; a payload offset inside the header.
  bad = Files();
  bad.rlc.put32(120 + 32, static_cast<uint32_t>(bad.rlc.b.size()) - 0x10);
  Firmware failed = Firmware::kGpuInfo;
  CHECK(parse_firmware(Chip::kVega20, bad.views(), false, &fw, &failed) == PspPlanError::kBadImage && failed == Firmware::kRlc);
  bad = Files();
  bad.sdma1.put16(8, 2);
  CHECK(parse_firmware(Chip::kVega20, bad.views(), false, &fw, &failed) == PspPlanError::kBadImage && failed == Firmware::kSdma1);
  bad = Files();
  bad.smc.put32(24, 16);
  CHECK(parse_firmware(Chip::kVega20, bad.views(), false, &fw, &failed) == PspPlanError::kBadImage && failed == Firmware::kSmc);
  // A plan from parsed firmware that lacks parts the chip needs.
  Gfx9Firmware empty;
  CHECK(plan_psp_images(Chip::kVega20, empty, &plan) == PspPlanError::kMissingImage);
}

// Every truncation of every file, and every bit of every header byte flipped: never a crash, never a part outside the file.
void test_truncation_and_flips() {
  Files files;
  File* all[] = {&files.pfp, &files.me, &files.ce, &files.mec, &files.mec2, &files.rlc, &files.sdma0, &files.sdma1, &files.smc};
  uint32_t refused = 0, checked = 0;
  for (File* f : all) {
    const std::vector<uint8_t> original = f->b;
    for (size_t n = 1; n < original.size(); n += (n < 200 ? 1 : 97)) {
      f->b.assign(original.begin(), original.begin() + static_cast<long>(n));
      Gfx9Firmware fw;
      ++checked;
      refused += parse_firmware(Chip::kVega20, files.views(), false, &fw) != PspPlanError::kNone;
    }
    for (size_t byte = 0; byte < 160 && byte < original.size(); ++byte) {
      for (int bit = 0; bit < 8; ++bit) {
        f->b = original;
        f->b[byte] ^= static_cast<uint8_t>(1u << bit);
        Gfx9Firmware fw;
        if (parse_firmware(Chip::kVega20, files.views(), false, &fw) != PspPlanError::kNone) continue;
        PspPlan plan;
        if (plan_psp_images(Chip::kVega20, fw, &plan) != PspPlanError::kNone) continue;
        // Whatever was accepted lies inside one of the files.
        for (uint32_t i = 0; i < plan.count; ++i) {
          bool inside = false;
          for (File* g : all) {
            const uint8_t* lo = g->b.data();
            inside |= plan.images[i].bytes.data() >= lo && plan.images[i].bytes.data() + plan.images[i].bytes.size() <= lo + g->b.size();
          }
          CHECK(inside);
        }
      }
    }
    f->b = original;
    Gfx9Firmware fw;
    CHECK(parse_firmware(Chip::kVega20, files.views(), false, &fw) == PspPlanError::kNone);
  }
  CHECK(refused == checked);   // a file cut short never matches its size_bytes
}

void test_options() {
  PspLoadContext context;
  amd_fw::PspLoadOptions o = psp_load_options(Chip::kVega10, context);
  CHECK(!o.apu && o.display_hardware && !o.ras_enabled && !o.memory_training && !o.skip.has(UcodeId::Smc));
  CHECK((o.tas & amd_fw::ta_bit(amd_fw::TaImage::Hdcp)) && (o.tas & amd_fw::ta_bit(amd_fw::TaImage::Dtm)) &&
        !(o.tas & amd_fw::ta_bit(amd_fw::TaImage::Ras)));
  context.ras_enabled = true;
  context.xgmi_hive = true;
  o = psp_load_options(Chip::kVega10, context);   // no RAS and no XGMI on Vega 10
  CHECK(!o.ras_enabled && !o.xgmi_hive && !(o.tas & amd_fw::ta_bit(amd_fw::TaImage::Ras)));
  o = psp_load_options(Chip::kArcturus, context);
  CHECK(o.ras_enabled && o.xgmi_hive && !o.display_hardware && (o.tas & amd_fw::ta_bit(amd_fw::TaImage::Ras)) &&
        !(o.tas & amd_fw::ta_bit(amd_fw::TaImage::Hdcp)) && !(o.tas & amd_fw::ta_bit(amd_fw::TaImage::SecureDisplay)));
  context.sriov = true;
  context.in_reset = true;
  context.resume = true;
  context.runtime_pm_baco = true;
  o = psp_load_options(Chip::kAldebaran, context);
  CHECK(o.skip.has(UcodeId::Smc) && o.in_reset && o.resume && o.runtime_pm_baco && o.sriov_autoload_id == UcodeId::RlcG);
  o = psp_load_options(Chip::kPicasso, PspLoadContext());
  CHECK(o.apu && o.display_hardware);
  // FirmwarePspSmu has a PSP variant for every MP0 of 1.3 except Renoir's 12.0.0 (gap G-PSP1200).
  const Chip chips[] = {Chip::kVega10, Chip::kVega12, Chip::kVega20, Chip::kRaven, Chip::kPicasso, Chip::kRaven2,
                        Chip::kGreenSardine, Chip::kArcturus, Chip::kAldebaran};
  for (const Chip chip : chips) CHECK(psp_supported(chip));
  CHECK(!psp_supported(Chip::kRenoir));
  CHECK(psp_version(Chip::kVega20).is(11, 0, 2) && psp_version(Chip::kVega10).is(9, 0, 0) && psp_version(Chip::kAldebaran).is(13, 0, 2));
}

// The whole PSP load of a Vega 20 (MP0 11.0.2) with this plan, against the FirmwarePspSmu unit's PSP model.
void test_through_loader() {
  constexpr uint32_t kLoadIpFw = 6;
  Files files;
  FakeAmdFwGpu gpu;
  gpu.set_segment(amd_fw::Ip::Mp0, 0, 0x16000);
  gpu.set_segment(amd_fw::Ip::Mp0, 1, 0x20000);
  gpu.set_segment(amd_fw::Ip::Mp0, 2, 0x30000);
  gpu.set_segment(amd_fw::Ip::Mp0, 3, 0x38000);
  FakeDriverTime time;
  amd_fw::AmdFwPsp psp(gpu, time);
  const amd_fw::IpVersion mp0 = psp_version(Chip::kVega20);
  CHECK(psp.init(mp0, false) == amd_fw::PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);

  Gfx9Firmware fw;
  CHECK(parse_firmware(Chip::kVega20, files.views(), false, &fw) == PspPlanError::kNone);
  PspPlan plan;
  CHECK(plan_psp_images(Chip::kVega20, fw, &plan) == PspPlanError::kNone);
  amd_fw::GpuBuffer firmware;
  CHECK(gpu.allocate(plan.buffer_bytes, 4096, amd_fw::Placement::Gtt, &firmware));
  std::vector<amd_fw::PspUcode> list(plan.count);
  CHECK(fill_psp_buffer(plan, firmware.cpu, firmware.gpu_address, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kNone);

  struct Hooks final : amd_fw::IPspLoadHooks {
    amd_fw::PspStatus train_memory() override { return amd_fw::PspStatus::Ok; }
    bool prepare_mp1_for_unload() override { return true; }
    bool ta_started(amd_fw::TaImage, uint32_t, const amd_fw::GpuBuffer&) override { return true; }
  } hooks;
  amd_fw::PspLoadInputs inputs;
  inputs.ucodes = ArrayView<const amd_fw::PspUcode>(list.data(), list.size());
  amd_fw::PspLoadOptions options = psp_load_options(Chip::kVega20, PspLoadContext());
  amd_fw::PspLoadReport report;
  amd_fw::AmdFwPspLoader loader(gpu, psp, hooks);
  CHECK(loader.load(mp0, false, inputs, options, &report) == amd_fw::PspStatus::Ok);
  CHECK(report.failed_step == amd_fw::PspLoadStep::None);

  std::vector<amd_fw::PspUcode> sorted = list;
  for (size_t i = 0; i < sorted.size(); ++i) {
    for (size_t j = i + 1; j < sorted.size(); ++j) {
      if (static_cast<uint32_t>(sorted[j].id) < static_cast<uint32_t>(sorted[i].id)) std::swap(sorted[i], sorted[j]);
    }
  }
  size_t next = 0;
  for (const FakeAmdFwPsp::Command& command : fake.commands) {
    if (command.id != kLoadIpFw) continue;
    CHECK(next < sorted.size());
    if (next >= sorted.size()) break;
    const amd_fw::PspUcode& u = sorted[next++];
    const uint8_t* b = command.body.data();
    CHECK(le32(b) == static_cast<uint32_t>(u.gpu_address) && le32(b + 4) == static_cast<uint32_t>(u.gpu_address >> 32) && le32(b + 8) == u.size);
    const uint16_t want_type = amd_fw::psp_fw_type(mp0, u.id);
    CHECK(want_type != amd_fw::kNoFwType && le32(b + 12) == want_type);
  }
  CHECK(next == sorted.size());
  CHECK(report.loaded.has(UcodeId::Smc) && report.loaded.has(UcodeId::CpMec2Jt) && report.loaded.has(UcodeId::RlcRestoreListSrmMem) &&
        report.loaded.has(UcodeId::Sdma1));
  CHECK(loader.suspend() == amd_fw::PspStatus::Ok);
  gpu.release(firmware);
}

}  // namespace

int main() {
  test_vega10_bare_metal();
  test_vega10_vf();
  test_arcturus();
  test_apus_and_aldebaran();
  test_vcn_image();
  test_uvd_image();
  test_missing_and_bad();
  test_truncation_and_flips();
  test_options();
  test_through_loader();
  if (g_failed) {
    printf("AmdGfx9PspLoadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9PspLoadTest: all passed\n");
  return 0;
}
