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

// The VPR scrub of docs/Hardware/Nvidia/TuringAndLater.md 7.2 step 2 and 16 through NvTuringVpr, against the Falcon unit's falcon model
// (tests/FakeNvFalcon.hpp, used as it is) standing for NVDEC0 at the base the device information table gives, and a 0x1fa80c that stays
// locked until the "scrubber" the model runs has checked what was loaded: Turing (HS v1 by PIO) and GA102 (HS v2 by DMA with the fused
// signature); not locked, image missing, scrubber failing, VRAM still locked, never halting, no NVDEC0, every truncated image, memory
// running out, a dead GPU, a blocked register and the GSP-only chips.
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVpr.hpp"

using namespace hardware::nv_turing;
namespace fa = hardware::nv_falcon;
namespace mf = hardware::nv_memfifo;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;
using S = NvTuringVprStatus;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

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

// An HS v1 image (Falcon.Structures.md nvfw_bin_hdr + nvfw_hs_header + load header): image at 0x100, non-secure code 0..0x100, one
// secure app 0x100..0x300, data 0x400..0x500, the signature patched at image offset 0x410; debug signature bytes 0xd0.., production 0xa0...
File hs_v1() {
  File f;
  f.put32(0x00, fa::kBinMagicIndirect);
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

// An HS v2 image for NVDEC (engine bit 2), fuse version 5, ucode 3, three signatures (0x10.., 0x30.., 0x50..); image at 0x200, app 0 at
// 0x100, data at 0x200, signature at image offset 0x210.
File hs_v2() {
  File f;
  f.put32(0x00, fa::kBinMagicIndirect);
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

constexpr uint32_t kNvdecPtopBase = 0x084000;
constexpr uint8_t kNvdecReset = 15;

// The engines of a device information table with NVDEC0 (and a copy engine), as NvTuringBringUp classifies them.
NvTuringEngines engines_with_nvdec(uint16_t chipset, bool nvdec = true) {
  mf::NvMemFifoTopology topology;
  mf::NvMemFifoEngine ce;
  ce.type = mf::kNvmfEngineCe;
  ce.has_type = ce.recognized = true;
  topology.engines[topology.count++] = ce;
  if (nvdec) {
    mf::NvMemFifoEngine e;
    e.type = mf::kNvmfEngineNvdec;
    e.has_type = e.recognized = true;
    e.instance = 0;
    e.mmio_base = kNvdecPtopBase;
    e.has_reset = true;
    e.reset = kNvdecReset;
    topology.engines[topology.count++] = e;
  }
  NvTuringEngines engines;
  CHECK(nv_turing_classify_engines(chip(chipset), topology, &engines) == NvTuringBringUpStatus::Ok);
  return engines;
}

// One GPU with NVDEC0 and VPR locked until the scrubber runs.
struct Rig {
  explicit Rig(uint16_t chipset) : gpu(uint32_t{chipset} << 20) {
    CHECK(fa::nv_falcon_chip(chipset, &fchip));
    fa::NvFalconEngineSpec spec;
    spec.ptop_base = kNvdecPtopBase;
    spec.enable_mask = 1u << kNvdecReset;
    CHECK(fa::nv_falcon_config(fchip, fa::NvFalconEngine::Nvdec, spec, &config) == fa::NvFalconStatus::Ok);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = config.pmc_enable;
    o.imem_bytes = 0x8000;
    o.dmem_bytes = 0x4000;
    o.debug_register = config.debug_register;
    o.debug_value = 1u << 20;   // a debug board: the debug signature
    if (fchip.ga102_or_later) {
      o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
      o.ga102 = true;
      o.riscv = true;
      o.security = 2;
    }
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    gpu.bar.define(0x1fa80c).on_read([this](uint64_t) -> uint64_t {
      if (dead) return 0xffffffffu;
      if (blocked) return 0xbadf1100u;
      return locked ? 0x13 : 0x03;
    });
  }
  FakeNvGpu gpu;
  fa::NvFalconChip fchip;
  fa::NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  bool locked = true, dead = false, blocked = false;
};

void turing() {
  Rig rig(0x164);
  const File file = hs_v1();
  const NvTuringEngines engines = engines_with_nvdec(0x164);
  Rig* r = &rig;
  rig.model->on_start = [r](FakeNvFalcon& f) {
    // Loaded by PIO without a bootloader: boot vector 0, the secure app in IMEM, the debug signature patched into DMEM.
    const bool ok = f.boot_vector_at_start() == 0 && f.imem_secure(1) && f.dmem(0x10, 1)[0] == 0xd0;
    if (ok) r->locked = false;
    f.halt(ok ? 0 : 0xbad);
  };
  NvTuringVprResult result;
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::Ok);
  CHECK(result.locked && result.ran && !result.image_missing && result.mailbox0 == 0 && !rig.locked && rig.model->starts() == 1);
  // Read here (to report the lock and to skip a missing image), by the falcon layer before the run and again after it (7.2 step 2).
  CHECK(rig.gpu.bar.read_count(0x1fa80c) == 3);
  CHECK(rig.model->violations().empty());
  // The caller's file is not patched.
  CHECK(file.bytes[0x100 + 0x410] == static_cast<uint8_t>(0x01 + 0x410));

  // Not locked: nothing runs.
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::Ok);
  CHECK(!result.locked && !result.ran && rig.model->starts() == 1);

  // Locked without an image: reported, VRAM left locked (nouveau warns).
  rig.locked = true;
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, ConstByteView(), &result) == S::Ok);
  CHECK(result.locked && result.image_missing && !result.ran && rig.model->starts() == 1);

  // The scrubber fails; it halts with 0 but VRAM stays locked; it never halts.
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0x0bad); };
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::IoError);
  CHECK(result.ran && result.mailbox0 == 0x0bad);
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0); };
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::IoError);
  CHECK(result.ran && result.mailbox0 == 0);
  rig.model->on_start = nullptr;
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::Timeout);

  // No NVDEC0 in the table.
  const uint32_t starts = rig.model->starts();
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines_with_nvdec(0x164, false), file.view(), &result) ==
        S::NoEngine);
  // Every truncated image is refused before the falcon is touched.
  for (size_t n = 1; n < file.bytes.size(); n += (n < 0x100 ? 1 : 61)) {
    CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, ConstByteView(file.bytes.data(), n), &result) ==
          S::BadImage);
  }
  CHECK(rig.model->starts() == starts);
  // Memory running out for the copy.
  drivertest::DmaArena tiny(256);
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, tiny, engines, file.view(), &result) == S::OutOfMemory);
  CHECK(rig.model->starts() == starts);
  // A blocked register, a dead GPU.
  rig.blocked = true;
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::Blocked);
  rig.blocked = false;
  rig.dead = true;
  CHECK(nv_turing_vpr_scrub(chip(0x164), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::Dead);
  CHECK(!result.ran);
}

void ampere() {
  Rig rig(0x172);
  const File file = hs_v2();
  const NvTuringEngines engines = engines_with_nvdec(0x172);
  rig.gpu.bar.poke(0x824108, 0x000f);   // NVDEC ucode 3: fuse version 4, signature index 1
  const uint32_t p2 = rig.config.base + rig.config.falcon2;
  Rig* r = &rig;
  drivertest::RegisterModel* bar = &rig.gpu.bar;
  rig.model->on_start = [r, p2, bar](FakeNvFalcon& f) {
    // Loaded by DMA and verified by the boot ROM: app 0's offset as the boot vector, the fused signature in DMEM.
    const std::vector<uint8_t> sig = f.dmem(static_cast<uint32_t>(bar->peek(p2 + 0x210)), 0x20);
    const bool ok = f.boot_vector_at_start() == 0x100 && f.imem_secure(0) && sig.size() == 0x20 && sig[0] == 0x30;
    if (ok) r->locked = false;
    f.halt(ok ? 0 : 0x0bad0001);
  };
  NvTuringVprResult result;
  CHECK(nv_turing_vpr_scrub(chip(0x172), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::Ok);
  CHECK(result.ran && !rig.locked && result.mailbox0 == 0 && rig.gpu.bar.read_count(0x824108) == 1);
  CHECK(rig.model->violations().empty());
  // A fuse that selects another signature: the boot ROM refuses, VRAM stays locked.
  rig.locked = true;
  rig.gpu.bar.poke(0x824108, 0x0007);
  CHECK(nv_turing_vpr_scrub(chip(0x172), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, file.view(), &result) == S::IoError);
  CHECK(rig.locked && result.mailbox0 == 0x0bad0001);
  // A Turing image on GA102 is not an HS v2 image.
  CHECK(nv_turing_vpr_scrub(chip(0x172), rig.gpu.bar, rig.gpu.time, rig.gpu.arena, engines, hs_v1().view(), &result) == S::BadImage);
}

void chips() {
  FakeNvGpu gpu(0x19400000);
  const NvTuringEngines engines;
  NvTuringVprResult result;
  for (uint16_t gsp_only : {0x170, 0x194, 0x180, 0x1b2}) {
    CHECK(nv_turing_vpr_scrub(chip(gsp_only), gpu.bar, gpu.time, gpu.arena, engines, ConstByteView(), &result) == S::Unsupported);
  }
  CHECK(gpu.bar.accesses().empty());
  CHECK(nv_turing_vpr_status_name(S::IoError)[0] != '?' && nv_turing_vpr_status_name(S::NoEngine)[0] != '?');
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  turing();
  ampere();
  chips();
  return nvturingtest::report("NvTuringVprTest");
}
