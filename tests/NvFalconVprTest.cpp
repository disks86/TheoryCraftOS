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

// The VPR scrubber of Falcon.md 13.2 (checklist item 10: L3) against an NVDEC falcon of tests/FakeNvFalcon.hpp whose "scrubber" checks
// what was loaded (HS v1 by PIO on GP102/TU102, HS v2 by DMA with the fused signature on GA102), clears the VPR lock and halts with the
// MAILBOX0 the real image reports. The VPR registers are modelled as the document gives them (GP102: write 2 to 0x100cd0, bit 4 of the
// read-back; TU102+: 0x1fa80c bit 4).
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconVpr.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

struct File {
  std::vector<uint8_t> bytes;
  void put32(size_t at, uint32_t v) {
    if (bytes.size() < at + 4) bytes.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void fill(size_t at, size_t n, uint8_t seed) {
    if (bytes.size() < at + n) bytes.resize(at + n, 0);
    for (size_t i = 0; i < n; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}

// An HS v1 scrubber (layout of Falcon.Structures.md): image at 0x100: non-secure 0..0x100, secure 0x100..0x300, data 0x400..0x500 with the
// signature at image 0x410; debug signature 0xd0.., production 0xa0...
File hs_v1() {
  File f;
  f.put32(0x00, kBinMagicIndirect);
  f.put32(0x04, 1);
  f.put32(0x08, 0x600);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x100);
  f.put32(0x14, 0x500);
  f.put32(0x20, 0x80);
  f.put32(0x24, 0x10);
  f.put32(0x28, 0x90);
  f.put32(0x2c, 0x10);
  f.put32(0x30, 0xa0);
  f.put32(0x34, 0xa4);
  f.put32(0x38, 0x40);
  f.put32(0x3c, 0x24);
  f.put32(0x40, 0);
  f.put32(0x44, 0x100);
  f.put32(0x48, 0x400);
  f.put32(0x4c, 0x100);
  f.put32(0x50, 2);
  f.put32(0x54, 0x100);
  f.put32(0x58, 0x300);
  f.put32(0x5c, 0x200);
  f.put32(0x60, 0x100);
  f.fill(0x80, 0x10, 0xd0);
  f.fill(0x90, 0x10, 0xa0);
  f.put32(0xa0, 0x410);
  f.put32(0xa4, 0);
  f.fill(0x100, 0x500, 0x01);
  return f;
}

// An HS v2 scrubber for NVDEC (engine bit 2), fuse version 5, ucode 3, three signatures (0x10.., 0x30.., 0x50..); image at 0x200 with app 0
// at 0x100 and data at 0x200, signature at image 0x210.
File hs_v2() {
  File f;
  f.put32(0x00, kBinMagicIndirect);
  f.put32(0x04, 2);
  f.put32(0x08, 0x500);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x200);
  f.put32(0x14, 0x300);
  f.put32(0x20, 0x100);
  f.put32(0x24, 0x60);
  f.put32(0x28, 0xc0);
  f.put32(0x2c, 0xc4);
  f.put32(0x30, 0xd0);
  f.put32(0x34, 12);
  f.put32(0x38, 0xc8);
  f.put32(0x3c, 0x60);
  f.put32(0x40, 0x24);
  f.put32(0x60, 0);
  f.put32(0x64, 0x100);
  f.put32(0x68, 0x200);
  f.put32(0x6c, 0x100);
  f.put32(0x70, 1);
  f.put32(0x74, 0x100);
  f.put32(0x78, 0x100);
  f.put32(0xc0, 0x210);
  f.put32(0xc4, 0);
  f.put32(0xc8, 3);
  f.put32(0xd0, 5);
  f.put32(0xd4, 4);
  f.put32(0xd8, 3);
  f.fill(0x100, 0x20, 0x10);
  f.fill(0x120, 0x20, 0x30);
  f.fill(0x140, 0x20, 0x50);
  f.fill(0x200, 0x300, 0x80);
  return f;
}

// One GPU with its NVDEC and a VPR that is locked until the scrubber runs.
struct Rig {
  explicit Rig(uint32_t chipset) : gpu(chipset << 20), chip(chip_of(chipset)) {
    NvFalconEngineSpec spec;
    spec.ptop_base = 0x084000;
    spec.enable_mask = 1u << 15;
    if (nv_falcon_config(chip, NvFalconEngine::Nvdec, spec, &config) != NvFalconStatus::Ok) printf("  no NVDEC config\n");
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = config.pmc_enable;
    o.imem_bytes = 0x8000;
    o.dmem_bytes = 0x4000;
    o.debug_register = config.debug_register;
    o.debug_value = 1u << 20;   // a debug board: the debug signature
    if (chip.ga102_or_later) {
      o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
      o.ga102 = true;
      o.riscv = true;
      o.security = 2;
    }
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
    // GP102: a write of 2 latches the state into the read-back; TU102+: a status register.
    gpu.bar.define(0x100cd0).on_write([this](uint64_t v) { gp102_latched = (v == 2) && locked; });
    gpu.bar.define(0x100cd0).on_read([this](uint64_t) -> uint64_t { return gp102_latched ? 0x10 : 0; });
    gpu.bar.define(0x1fa80c).on_read([this](uint64_t) -> uint64_t { return dead ? 0xffffffffu : (locked ? 0x13 : 0x03); });
  }
  FakeNvGpu gpu;
  NvFalconChip chip;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> falcon;
  bool locked = true, gp102_latched = false, dead = false;
};

bool clean(const FakeNvFalcon& f) {
  const auto list = f.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

void run_v1(uint32_t chipset) {
  Rig rig(chipset);
  File file = hs_v1();
  NvFalconHsImage image;
  CHECK(nv_falcon_parse_hs_v1(file.view(), &image) == NvFalconStatus::Ok);
  std::vector<uint8_t> copy(image.image.data(), image.image.data() + image.image.size());
  NvFalconVprScrub scrub;
  scrub.v1.image = &image;
  scrub.v1.image_bytes = ByteView(copy.data(), copy.size());
  scrub.v1.boot.expected_mailbox0 = 0x1d;   // overridden: the scrubber's success is 0
  Rig* r = &rig;
  rig.model->on_start = [r](FakeNvFalcon& f) {
    const bool ok = f.boot_vector_at_start() == 0 && f.imem_secure(1) && f.dmem(0x10, 1)[0] == 0xd0;
    if (ok) r->locked = false;
    f.halt(ok ? 0 : 0xbad);
  };
  bool ran = false;
  NvFalconBootResult result;
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran, &result) == NvFalconStatus::Ok);
  CHECK(ran && result.mailbox0 == 0 && !rig.locked && rig.model->starts() == 1);
  if (rig.chip.generation == NvFalconGeneration::SecureBootSec2) {
    CHECK(rig.gpu.bar.writes_to(0x100cd0).size() == 2);   // one query before, one after
    CHECK(rig.gpu.bar.read_count(0x1fa80c) == 0);
  } else {
    CHECK(rig.gpu.bar.read_count(0x1fa80c) == 2 && rig.gpu.bar.writes_to(0x100cd0).empty());
  }
  CHECK(clean(*rig.model));

  // Unlocked: nothing runs.
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran, &result) == NvFalconStatus::Ok);
  CHECK(!ran && rig.model->starts() == 1);
  bool needed = true;
  CHECK(nv_falcon_vpr_scrub_needed(rig.gpu.bar, rig.chip, &needed) == NvFalconStatus::Ok && !needed);

  // The scrubber fails; the scrubber halts with 0 but leaves VPR locked.
  rig.locked = true;
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0x0bad); };
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran, &result) == NvFalconStatus::FirmwareError && ran && result.mailbox0 == 0x0bad);
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0); };
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran, &result) == NvFalconStatus::FirmwareError && ran);
  // It never halts.
  rig.model->on_start = nullptr;
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran, &result) == NvFalconStatus::Timeout);
  // A bootloader is not how the scrubber is loaded.
  NvFalconHsBootloader bootloader;
  scrub.v1.bootloader = &bootloader;
  const uint32_t starts = rig.model->starts();
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran, &result) == NvFalconStatus::BadArgument && !ran);
  CHECK(rig.model->starts() == starts);
}

void test_v1() {
  run_v1(0x132);   // GP102
  run_v1(0x140);   // GV100 (the GP102 query)
  run_v1(0x162);   // TU102
}

void test_v2() {
  Rig rig(0x172);
  File file = hs_v2();
  NvFalconHsImage image;
  CHECK(nv_falcon_parse_hs_v2(file.view(), &image) == NvFalconStatus::Ok);
  hardware::driver::DmaBuffer buffer;
  CHECK(buffer.allocate(rig.gpu.arena, 0x300, 4096, hardware::driver::DmaZone::Below4G));
  CHECK(buffer.view().first(image.image.size()).copy_from(image.image));
  rig.gpu.bar.poke(0x824108, 0x000f);   // NVDEC ucode 3: fuse version 4, signature index 1
  NvFalconVprScrub scrub;
  scrub.v2.image = &image;
  scrub.v2.image_bytes = buffer.view();
  const uint32_t p2 = rig.config.base + rig.config.falcon2;
  Rig* r = &rig;
  drivertest::RegisterModel* bar = &rig.gpu.bar;
  rig.model->on_start = [r, p2, bar](FakeNvFalcon& f) {
    const std::vector<uint8_t> sig = f.dmem(static_cast<uint32_t>(bar->peek(p2 + 0x210)), 0x20);
    const bool ok = f.boot_vector_at_start() == 0x100 && f.imem_secure(0) && sig.size() == 0x20 && sig[0] == 0x30;
    if (ok) r->locked = false;
    f.halt(ok ? 0 : 0x0bad0001);
  };
  bool ran = false;
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran) == NvFalconStatus::Ok && ran && !rig.locked);
  CHECK(rig.gpu.bar.read_count(0x824108) == 1);
  CHECK(clean(*rig.model));
  // A signature the fuse does not select: the boot ROM refuses.
  rig.locked = true;
  rig.gpu.bar.poke(0x824108, 0x0007);   // fuse version 3: index 2
  NvFalconBootResult result;
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0x0bad0001);
  CHECK(rig.locked);
  // A dead GPU.
  rig.dead = true;
  CHECK(nv_falcon_vpr_scrub(*rig.falcon, rig.chip, scrub, &ran) == NvFalconStatus::DeviceLost && !ran);
}

void test_chips() {
  CHECK(nv_falcon_vpr_query(chip_of(0x120)) == NvFalconVprQuery::None);   // GM200
  CHECK(nv_falcon_vpr_query(chip_of(0x13b)) == NvFalconVprQuery::None);   // GP10B
  CHECK(nv_falcon_vpr_query(chip_of(0x170)) == NvFalconVprQuery::None);   // GA100
  CHECK(nv_falcon_vpr_query(chip_of(0x138)) == NvFalconVprQuery::Gp102);  // GP108
  CHECK(nv_falcon_vpr_query(chip_of(0x168)) == NvFalconVprQuery::Tu102);  // TU117
  CHECK(nv_falcon_vpr_query(chip_of(0x177)) == NvFalconVprQuery::Tu102);  // GA107
  FakeNvGpu gpu(0x12000000);
  bool needed = false;
  CHECK(nv_falcon_vpr_scrub_needed(gpu.bar, chip_of(0x120), &needed) == NvFalconStatus::Unsupported);
  CHECK(gpu.bar.write_count() == 0);
  // A blocked read.
  gpu.bar.poke(0x1fa80c, 0xbadf1100);
  CHECK(nv_falcon_vpr_scrub_needed(gpu.bar, chip_of(0x162), &needed) == NvFalconStatus::PrivBlocked);
  // The falcon must be NVDEC.
  NvFalconConfig sec2;
  NvFalconEngineSpec spec;
  spec.enable_mask = 1u << 22;
  CHECK(nv_falcon_config(chip_of(0x162), NvFalconEngine::Sec2, spec, &sec2) == NvFalconStatus::Ok);
  NvFalcon falcon(gpu.bar, gpu.time, sec2);
  bool ran = true;
  CHECK(nv_falcon_vpr_scrub(falcon, chip_of(0x162), NvFalconVprScrub{}, &ran) == NvFalconStatus::BadArgument && !ran);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_v1();
  test_v2();
  test_chips();
  if (g_failed) {
    printf("NvFalconVprTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconVprTest: all passed\n");
  return 0;
}
