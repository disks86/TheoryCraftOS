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

// Host test of AmdAtomPost (docs/Hardware/AMD/AtomBios.md 7.4, 7.5, 7.6): the scratch plan of legacy and atomfirmware images (default size,
// sizes from the VRAM usage table, the SR-IOV message reservation, the 2.2 regions on a virtual function and their no-reservation flag),
// the S2/S6 setup, the post tests, and both ASIC_Init forms run through the interpreter with a synthetic ASIC_Init that copies its PS into
// registers and sets BIOS_SCRATCH_7 bit 9. Truncated tables fall back or fail as the header says.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> out;
  for (uint32_t v : values) out.insert(out.end(), {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
  return out;
}

std::vector<uint8_t> cat_bytes(std::vector<uint8_t> a, const std::vector<uint8_t>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

// Opens an image built by `b` (kept alive in `bytes`).
bool open(ImageBuilder& b, std::vector<uint8_t>& bytes, AmdAtomImage& image) {
  bytes = b.build();
  return image.open(ConstByteView(bytes.data(), bytes.size())) == AtomError::None;
}

ImageBuilder atomfirmware_builder() {
  ImageBuilder b;
  b.bytes()[ImageBuilder::kRomHeader + 2] = 2;   // ROM header 2.1
  return b;
}

void test_plan_legacy() {
  // No VRAM usage table: 20 KB, the caller's base.
  {
    ImageBuilder b;
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, kAmdgpuLegacyScratchBase, false, &plan) == AtomError::None);
    CHECK(plan.scratch_bytes == kDefaultScratchBytes && plan.scratch_base == 0x5C9 && !plan.atomfirmware && plan.reservation_count == 0);
  }
  // 64 KB of firmware use: the scratch is 64 KB.
  {
    ImageBuilder b;
    b.data(data::kVRAM_UsageByFirmware, cat_bytes(words({0x0003FF00}), {64, 0, 0, 0}));
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0x10, false, &plan) == AtomError::None);
    CHECK(plan.scratch_bytes == 64 * 1024 && plan.scratch_base == 0x10 && plan.reservation_count == 0);
  }
  // Size 0: the default.
  {
    ImageBuilder b;
    b.data(data::kVRAM_UsageByFirmware, cat_bytes(words({0x0003FF00}), {0, 0, 0, 0}));
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0x10, false, &plan) == AtomError::None && plan.scratch_bytes == kDefaultScratchBytes);
  }
  // SR-IOV message share (flags 2): the block is reserved, the scratch keeps the default.
  {
    ImageBuilder b;
    b.data(data::kVRAM_UsageByFirmware, cat_bytes(words({0x80001000}), {16, 0, 0, 0}));
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0x10, false, &plan) == AtomError::None);
    CHECK(plan.scratch_bytes == kDefaultScratchBytes && plan.reservation_count == 1);
    CHECK(plan.reservations[0].offset == (uint64_t{0x1000} << 10) && plan.reservations[0].bytes == 16 * 1024);
  }
  // A table too short for its first entry: ignored, default size.
  {
    ImageBuilder b;
    b.data(data::kVRAM_UsageByFirmware, words({0x00001000}));
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0x10, false, &plan) == AtomError::None && plan.scratch_bytes == kDefaultScratchBytes);
  }
  AmdAtomImage closed;
  AtomScratchPlan plan;
  CHECK(plan_scratch(closed, 0x10, false, &plan) == AtomError::NotOpen);
}

// firmware_info 3.1 with the scratch base and capability.
std::vector<uint8_t> firmware_info(uint32_t sclk, uint32_t mclk, uint32_t capability, uint32_t scratch_base) {
  // +4 revision, +8 sclk, +0xC mclk, +0x10 capability, +0x14 main call parser entry, +0x18 scratch base ... up to 72 bytes.
  std::vector<uint8_t> body = words({0x00010203, sclk, mclk, capability, 0, scratch_base});
  body.resize(72 - 4, 0);
  return body;
}

void test_plan_atomfirmware() {
  // 2.1: driver KB sets the scratch; capability and base from firmware_info.
  {
    ImageBuilder b = atomfirmware_builder();
    b.data(data::kFirmwareInfo, firmware_info(1, 1, 0x201, 0x4E8), 3, 1);
    b.data(data::kVRAM_UsageByFirmware, cat_bytes(words({0x00100000}), {0x00, 0x01, 0x20, 0x00}), 2, 1);
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0x5C9, false, &plan) == AtomError::None);
    CHECK(plan.atomfirmware && plan.scratch_base == 0x4E8 && plan.firmware_capability == 0x201);
    CHECK(plan.scratch_bytes == 32 * 1024 && plan.reservation_count == 0);
  }
  // 2.1 SR-IOV message share: reserve the firmware KB, default scratch.
  {
    ImageBuilder b = atomfirmware_builder();
    b.data(data::kFirmwareInfo, firmware_info(1, 1, 0, 0x4E8), 3, 1);
    b.data(data::kVRAM_UsageByFirmware, cat_bytes(words({0x80000400}), {8, 0, 0x20, 0}), 2, 1);
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0, false, &plan) == AtomError::None);
    CHECK(plan.scratch_bytes == kDefaultScratchBytes && plan.reservation_count == 1);
    CHECK(plan.reservations[0].offset == (uint64_t{0x400} << 10) && plan.reservations[0].bytes == 8 * 1024);
  }
  // 2.2: default scratch; on a VF both regions are reserved unless flag bit 30 is set.
  std::vector<uint8_t> v22 = words({0x00200000, 0x00000040, 0x40300000, 0x00000080});
  v22.resize(48 - 4, 0);
  for (bool vf : {false, true}) {
    ImageBuilder b = atomfirmware_builder();
    b.data(data::kFirmwareInfo, firmware_info(1, 1, 0, 0x4E8), 3, 4);
    b.data(data::kVRAM_UsageByFirmware, v22, 2, 2);
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0, vf, &plan) == AtomError::None);
    CHECK(plan.scratch_bytes == kDefaultScratchBytes);
    CHECK(plan.reservation_count == (vf ? 1 : 0));
    if (vf) CHECK(plan.reservations[0].offset == (uint64_t{0x200000} << 10) && plan.reservations[0].bytes == 0x40 * 1024);
  }
  v22[11] = 0;   // driver region 0 without the no-reservation flag
  {
    ImageBuilder b = atomfirmware_builder();
    b.data(data::kFirmwareInfo, firmware_info(1, 1, 0, 0x4E8), 3, 4);
    b.data(data::kVRAM_UsageByFirmware, v22, 2, 3);
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0, true, &plan) == AtomError::None);
    CHECK(plan.reservation_count == 2 && plan.reservations[1].offset == (uint64_t{0x300000} << 10) && plan.reservations[1].bytes == 0x80 * 1024);
  }
  // No firmware info, or one too short for the scratch base.
  {
    ImageBuilder b = atomfirmware_builder();
    std::vector<uint8_t> bytes;
    AmdAtomImage image;
    CHECK(open(b, bytes, image));
    AtomScratchPlan plan;
    CHECK(plan_scratch(image, 0, false, &plan) == AtomError::TableMissing);
    ImageBuilder c = atomfirmware_builder();
    c.data(data::kFirmwareInfo, words({1, 2, 3, 4}), 3, 1);
    CHECK(open(c, bytes, image));
    CHECK(plan_scratch(image, 0, false, &plan) == AtomError::BadRevision && plan.scratch_base == 0);
  }
}

void test_scratch_registers_and_post_tests() {
  FakeAtomHost host;
  host.regs[0x5C9 + 2] = 0xFFFFFFFF;
  host.regs[0x5C9 + 6] = 0;
  init_scratch_registers(host, 0x5C9, true);
  CHECK(host.regs[0x5C9 + 2] == ~(0x20000000u | 0x10000u));
  CHECK(host.regs[0x5C9 + 6] == 0x20000000u);
  host.regs[0x10 + 2] = 0xFFFFFFFF;
  init_scratch_registers(host, 0x10, false);   // radeon before DCE4 keeps the DPMS bit
  CHECK(host.regs[0x10 + 2] == ~0x20000000u);
  host.regs[0x5C9 + 7] = 0xFFFFFDFF;
  CHECK(needs_post_scratch(host, 0x5C9));
  host.regs[0x5C9 + 7] = 0x200;
  CHECK(!needs_post_scratch(host, 0x5C9));
  CHECK(needs_post_memsize(0) && needs_post_memsize(0xFFFFFFFF) && !needs_post_memsize(0x1000));
}

// 7.4 radeon steps 2-3, with the byte offsets of the document worked out as dword indices here.
void test_radeon_post_check() {
  auto reads = [](const FakeAtomHost& host) {
    std::vector<uint32_t> out;
    for (const auto& a : host.log) {
      if (a.kind == 'r') out.push_back(a.index);
      CHECK(a.kind == 'r');   // the test only reads
    }
    return out;
  };
  bool posted = true;
  {
    // DCE4 with 6 CRTCs, none enabled, memsize 0: every CRTC_CONTROL read, then CONFIG_MEMSIZE (0x5428).
    FakeAtomHost host;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Dce4, 6, true}, &posted) == AtomError::None && !posted);
    CHECK(reads(host) == (std::vector<uint32_t>{0x6E70 / 4, (0x6E70 + 0xC00) / 4, (0x6E70 + 0x9800) / 4, (0x6E70 + 0xA400) / 4,
                                                (0x6E70 + 0xB000) / 4, (0x6E70 + 0xBC00) / 4, 0x5428 / 4}));
    // CRTC 5's master enable alone means posted, CONFIG_MEMSIZE unread.
    host.log.clear();
    host.regs[(0x6E70 + 0xBC00) / 4] = 1;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Dce4, 6, true}, &posted) == AtomError::None && posted);
    CHECK(reads(host).size() == 6);
    // A chip with two CRTCs does not read CRTC 5; bits other than 0 do not count.
    host.log.clear();
    host.regs[0x6E70 / 4] = 0xFFFFFFFEu;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Dce4, 2, true}, &posted) == AtomError::None && !posted);
    CHECK(reads(host) == (std::vector<uint32_t>{0x6E70 / 4, (0x6E70 + 0xC00) / 4, 0x5428 / 4}));
    host.regs[0x5428 / 4] = 0x100;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Dce4, 2, true}, &posted) == AtomError::None && posted);
    host.log.clear();
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Dce4, 0, true}, &posted) == AtomError::BadArgument && !posted);
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Dce4, 7, true}, &posted) == AtomError::BadArgument && !posted);
    CHECK(host.log.empty());
  }
  {
    // AVIVO: D1/D2CRTC_CONTROL bit 0.
    FakeAtomHost host;
    host.regs[0x6880 / 4] = 1;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Avivo, 0, true}, &posted) == AtomError::None && posted);
    CHECK(reads(host) == (std::vector<uint32_t>{0x6080 / 4, 0x6880 / 4}));
    host.regs[0x6880 / 4] = 2;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Avivo, 0, true}, &posted) == AtomError::None && !posted);
  }
  {
    // Before AVIVO: CRTC_GEN_CNTL / CRTC2_GEN_CNTL bit 25, then CONFIG_MEMSIZE at 0xF8.
    FakeAtomHost host;
    host.regs[0x3F8 / 4] = 1u << 24;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Legacy, 0, false}, &posted) == AtomError::None && !posted);
    CHECK(reads(host) == (std::vector<uint32_t>{0x50 / 4, 0x3F8 / 4, 0xF8 / 4}));
    host.regs[0x50 / 4] = 1u << 25;
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::Legacy, 0, false}, &posted) == AtomError::None && posted);
  }
  {
    // No display engine: CONFIG_MEMSIZE only.
    FakeAtomHost host;
    host.regs[0x5428 / 4] = 0xFFFFFFFFu;   // radeon: any non-zero value is posted
    CHECK(radeon_is_posted(host, {AtomRadeonDisplay::None, 0, true}, &posted) == AtomError::None && posted);
    CHECK(reads(host) == (std::vector<uint32_t>{0x5428 / 4}));
  }
}

// ASIC_Init: REG[0x100] <- PS0, REG[0x101] <- PS1, REG[0x102] <- PS2, REG[scratch7] |= 0x200.
std::vector<uint8_t> asic_init_code() {
  return {kMove + kDReg, attr(kSPs), 0x00, 0x01, 0, kMove + kDReg, attr(kSPs), 0x01, 0x01, 1, kMove + kDReg, attr(kSPs), 0x02, 0x01, 2,
          kOr + kDReg, attr(kSImm, 1, 0), 0xD0, 0x05, 0x00, 0x02, kEot};
}

struct PostRig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  bool open() {
    if (!::open(builder, bytes, image)) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
};

void test_asic_init_legacy() {
  PostRig rig;
  rig.builder.data(data::kFirmwareInfo, firmware_info(30000, 80000, 0, 0));
  rig.builder.command(command::kASIC_Init, asic_init_code(), 0, 64);
  rig.builder.command(command::kSpeedFanControl, {kMove + kDReg, attr(kSPs), 0x03, 0x01, 0, kEot}, 0, 64);
  CHECK(rig.open());
  rig.host.regs[0x103] = 0x55;
  CHECK(needs_post_scratch(rig.host, 0x5C9));
  AtomRun run;
  CHECK(asic_init_legacy(*rig.interp, rig.image, false, &run) == AtomError::None && run.ok());
  CHECK(rig.host.regs[0x100] == 30000 && rig.host.regs[0x101] == 80000 && rig.host.regs[0x102] == 0);
  CHECK(!needs_post_scratch(rig.host, 0x5C9));
  CHECK(rig.host.regs[0x103] == 0x55);
  CHECK(asic_init_legacy(*rig.interp, rig.image, true) == AtomError::None);
  CHECK(rig.host.regs[0x103] == 0);   // SpeedFanControl ran with a zeroed PS
  // Without SpeedFanControl in the image, asking for it is not an error.
  PostRig r2;
  r2.builder.data(data::kFirmwareInfo, firmware_info(30000, 80000, 0, 0));
  r2.builder.command(command::kASIC_Init, asic_init_code(), 0, 64);
  CHECK(r2.open());
  CHECK(asic_init_legacy(*r2.interp, r2.image, true) == AtomError::None);
  // A zero clock, no firmware info, no ASIC_Init: nothing runs.
  for (int c = 0; c < 3; ++c) {
    PostRig r;
    if (c == 0) r.builder.data(data::kFirmwareInfo, firmware_info(30000, 0, 0, 0));
    if (c == 2) r.builder.data(data::kFirmwareInfo, firmware_info(30000, 80000, 0, 0));
    if (c != 2) r.builder.command(command::kASIC_Init, asic_init_code(), 0, 64);
    CHECK(r.open());
    CHECK(asic_init_legacy(*r.interp, r.image, false) == (c == 2 ? AtomError::TableMissing : AtomError::NoClocks));
    CHECK(r.host.log.empty());
  }
  // A failing ASIC_Init reports the run.
  PostRig r3;
  r3.builder.data(data::kFirmwareInfo, firmware_info(30000, 80000, 0, 0));
  r3.builder.command(command::kASIC_Init, {kMove + kDReg, attr(kSPs), 0, 1, 16, kEot}, 0, 64);
  CHECK(r3.open());
  CHECK(asic_init_legacy(*r3.interp, r3.image, false, &run) == AtomError::PsOutOfRange && run.table == command::kASIC_Init);
}

void test_asic_init_v2_1() {
  PostRig rig;
  rig.builder.data(data::kFirmwareInfo, firmware_info(0x12345678, 0x00ABCDEF, 0, 0x5C9), 3, 4);
  rig.builder.command(command::kASIC_Init, asic_init_code(), 0, 72, 2, 1);
  CHECK(rig.open());
  CHECK(asic_init_v2_1(*rig.interp, rig.image, 0) == AtomError::None);
  CHECK(rig.host.regs[0x100] == 0x00345678 && rig.host.regs[0x101] == 0x00ABCDEF && rig.host.regs[0x102] == 0);
  CHECK(!needs_post_scratch(rig.host, 0x5C9));
  CHECK(asic_init_v2_1(*rig.interp, rig.image, 0x20) == AtomError::None);
  CHECK(rig.host.regs[0x101] == 0x20ABCDEF);
  // Revision 1.x or 2.0: refused before anything runs.
  for (uint8_t frev_crev : {uint8_t{0x11}, uint8_t{0x20}}) {
    PostRig r;
    r.builder.data(data::kFirmwareInfo, firmware_info(1, 1, 0, 0), 3, 4);
    r.builder.command(command::kASIC_Init, asic_init_code(), 0, 72, frev_crev >> 4, frev_crev & 0xF);
    CHECK(r.open());
    CHECK(asic_init_v2_1(*r.interp, r.image, 0) == AtomError::BadRevision);
    CHECK(r.host.log.empty());
  }
}

// 15.7 / 18 item 8: the scratch save and restore around suspend, the post test on resume, ASIC_Init after a full reset.
void test_resume_and_reset() {
  {
    FakeAtomHost host;
    for (uint32_t i = 0; i < 16; ++i) host.regs[0x5C9 + i] = 0x1000 + i;
    AtomScratchSave save;
    CHECK(save_scratch_registers(host, 0x5C9, 8, &save) == AtomError::None && save.count == 8 && save.values[7] == 0x1007);
    for (uint32_t i = 0; i < 16; ++i) host.regs[0x5C9 + i] = 0;   // power lost
    host.log.clear();
    restore_scratch_registers(host, save);
    CHECK(host.log.size() == 8);
    for (uint32_t i = 0; i < 8; ++i) CHECK(host.regs[0x5C9 + i] == 0x1000 + i);
    CHECK(host.regs[0x5C9 + 8] == 0);
    CHECK(save_scratch_registers(host, 0x5C9, 16, &save) == AtomError::None && save.count == 16);
    CHECK(save_scratch_registers(host, 0x5C9, 17, &save) == AtomError::BadArgument && save.count == 0);
    CHECK(save_scratch_registers(host, 0x5C9, 0, &save) == AtomError::BadArgument);
  }
  {
    FakeAtomHost host;
    host.regs[0x5C9 + 3] = 0x1;
    mark_engine_hung(host, 0x5C9, true);
    CHECK(host.regs[0x5C9 + 3] == (0x1 | 0x20000000u));
    host.log.clear();
    mark_engine_hung(host, 0x5C9, true);   // already set: no write
    CHECK(host.log.size() == 1 && host.log[0].kind == 'r');
    mark_engine_hung(host, 0x5C9, false);
    CHECK(host.regs[0x5C9 + 3] == 0x1);
  }
  // Resume, legacy form, BIOS_SCRATCH_7 test: posted GPU -> nothing runs; GPU that lost power -> ASIC_Init.
  {
    PostRig rig;
    rig.builder.data(data::kFirmwareInfo, firmware_info(30000, 80000, 0, 0));
    rig.builder.command(command::kASIC_Init, asic_init_code(), 0, 64);
    CHECK(rig.open());
    AtomPostPlan plan;
    plan.scratch_base = 0x5C9;
    rig.host.regs[0x5C9 + 7] = 0x200;
    AtomPostResult r = post_on_resume(*rig.interp, rig.image, rig.host, plan);
    CHECK(r.error == AtomError::None && !r.needed && !r.posted && rig.host.regs[0x100] == 0);
    rig.host.regs[0x5C9 + 7] = 0;
    r = post_on_resume(*rig.interp, rig.image, rig.host, plan);
    CHECK(r.error == AtomError::None && r.needed && r.posted && r.run.ok() && rig.host.regs[0x100] == 30000);
    CHECK(!needs_post_scratch(rig.host, 0x5C9));
    // CONFIG_MEMSIZE test (SI).
    plan.test = AtomPostTest::ConfigMemsize;
    rig.host.regs[0x100] = 0;
    rig.host.regs[0x150A] = 0x800;
    r = post_on_resume(*rig.interp, rig.image, rig.host, plan);
    CHECK(!r.needed && rig.host.regs[0x100] == 0);
    rig.host.regs[0x150A] = 0xFFFFFFFF;
    r = post_on_resume(*rig.interp, rig.image, rig.host, plan);
    CHECK(r.needed && r.posted && rig.host.regs[0x100] == 30000);
    // After a full reset: posted even when the test would say it is not needed, and the hung bit is cleared.
    rig.host.regs[0x100] = 0;
    rig.host.regs[0x5C9 + 3] = 0x20000000u | 0x4;
    plan.test = AtomPostTest::Scratch7;
    r = post_after_reset(*rig.interp, rig.image, rig.host, plan);
    CHECK(r.needed && r.posted && rig.host.regs[0x100] == 30000 && rig.host.regs[0x5C9 + 3] == 0x4);
  }
  // v2.1 form: memflag 0 on resume and after a reset.
  {
    PostRig rig;
    rig.builder.data(data::kFirmwareInfo, firmware_info(0x12345678, 0x00ABCDEF, 0, 0x5C9), 3, 4);
    rig.builder.command(command::kASIC_Init, asic_init_code(), 0, 72, 2, 1);
    CHECK(rig.open());
    AtomPostPlan plan;
    plan.form = AtomPostForm::V2_1;
    plan.scratch_base = 0x5C9;
    AtomPostResult r = post_on_resume(*rig.interp, rig.image, rig.host, plan);
    CHECK(r.posted && rig.host.regs[0x101] == 0x00ABCDEF);
    rig.host.regs[0x101] = 0;
    r = post_after_reset(*rig.interp, rig.image, rig.host, plan);
    CHECK(r.posted && rig.host.regs[0x101] == 0x00ABCDEF);
  }
  // A failing ASIC_Init: reported, and the hung bit stays set.
  {
    PostRig rig;
    rig.builder.data(data::kFirmwareInfo, firmware_info(30000, 80000, 0, 0));
    rig.builder.command(command::kASIC_Init, {kMove + kDReg, attr(kSPs), 0, 1, 16, kEot}, 0, 64);
    CHECK(rig.open());
    AtomPostPlan plan;
    plan.scratch_base = 0x5C9;
    rig.host.regs[0x5C9 + 3] = 0x20000000u;
    const AtomPostResult r = post_after_reset(*rig.interp, rig.image, rig.host, plan);
    CHECK(r.error == AtomError::PsOutOfRange && r.needed && !r.posted && r.run.table == command::kASIC_Init);
    CHECK(rig.host.regs[0x5C9 + 3] == 0x20000000u);
    rig.host.regs[0x5C9 + 7] = 0;
    CHECK(post_on_resume(*rig.interp, rig.image, rig.host, plan).error == AtomError::PsOutOfRange);
  }
}

}  // namespace

int main() {
  test_plan_legacy();
  test_plan_atomfirmware();
  test_scratch_registers_and_post_tests();
  test_radeon_post_check();
  test_asic_init_legacy();
  test_asic_init_v2_1();
  test_resume_and_reset();
  if (g_failed) {
    printf("AmdAtomPostTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomPostTest: all passed\n");
  return 0;
}
