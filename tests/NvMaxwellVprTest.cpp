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

// The VPR scrub of the Maxwell/Pascal unit against section 7.6 of docs/Hardware/Nvidia/MaxwellPascal.md: on GP104 and GP108 the query, the
// scrubber read from nvidia/<chip>/nvdec/scrubber.bin and run on the NVDEC falcon PTOP names (the Falcon unit's model, tests/FakeNvFalcon.hpp,
// read only), the second query; nothing read when VPR is not locked; the failures (no file, a broken file, a scrubber that fails or leaves
// VPR locked, no NVDEC, a lost GPU) with `locked` reported; no access on the chips without a scrubber.
//
// Assumptions of this model: 0x100cd0 latches "locked" into bit 4 when 2 is written (5.5); the scrubber is an HS v1 image built from the
// layout of Falcon.Structures.md; its firmware is a callback that unlocks VPR and halts with mailbox 0 = 0.
#include <memory>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVpr.hpp"

using namespace hardware::nv_maxwell;
using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;
using hardware::driver::MemoryFirmwareSource;

namespace {

constexpr uint32_t kNvdecBase = 0x084000, kNvdecReset = 15;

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

// An HS v1 image (nvfw_bin_hdr, nvfw_hs_header, nvfw_hs_load_header): image at 0x100 of 0x500 bytes, non-secure code 0..0x100, one secure
// app 0x100..0x300, data 0x400..0x500; debug signature 0xd0.., production 0xa0.., patched at image 0x410.
File scrubber() {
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

NvMaxwellFifoInfo engines_with_nvdec() {
  NvMaxwellFifoInfo info;
  info.engines[0].kind = NvMaxwellEngineKind::Gr;
  info.engines[1].kind = NvMaxwellEngineKind::Nvdec;
  info.engines[1].instance = 0;
  info.engines[1].engine_id = 2;
  info.engines[1].falcon_base = kNvdecBase;
  info.engines[1].has_reset = true;
  info.engines[1].reset = kNvdecReset;
  info.engine_count = 2;
  return info;
}

struct Rig {
  explicit Rig(uint16_t chipset) : gpu(nvmaxtest::boot0(chipset)), c(nvmaxtest::chip(chipset)) {
    NvFalconChip fchip;
    (void)nv_falcon_chip(chipset, &fchip);
    NvFalconEngineSpec spec;
    spec.ptop_base = kNvdecBase;
    spec.enable_mask = 1u << kNvdecReset;
    NvFalconConfig config;
    // Chips without NVDEC (GM20B, GP10B) keep the default configuration: the scrub never reaches the falcon there.
    (void)nv_falcon_config(fchip, NvFalconEngine::Nvdec, spec, &config);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = config.pmc_enable;
    o.imem_bytes = 0x8000;
    o.dmem_bytes = 0x4000;
    o.debug_register = config.debug_register;
    o.debug_value = 1u << 20;   // a debug board: the debug signature
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    gpu.bar.define(0x100cd0).on_write([this](uint64_t v) { latched = (v == 2) && locked; });
    gpu.bar.define(0x100cd0).on_read([this](uint64_t) -> uint64_t { return latched ? 0x10 : 0; });
    model->on_start = [this](FakeNvFalcon& f) {
      ++starts;
      // The image was loaded by PIO at boot vector 0 with the secure app and the debug signature patched into DMEM.
      const bool ok = f.boot_vector_at_start() == 0 && f.imem_secure(1) && f.dmem(0x10, 1)[0] == 0xd0;
      if (ok && unlock) locked = false;
      f.halt(ok ? mailbox : 0xbad);
    };
  }
  FakeNvGpu gpu;
  NvMaxwellChip c;
  std::unique_ptr<FakeNvFalcon> model;
  bool locked = true, latched = false, unlock = true;
  uint32_t mailbox = 0;
  int starts = 0;
};

void run_ok(uint16_t chipset, const char* path) {
  Rig rig(chipset);
  const File file = scrubber();
  const MemoryFirmwareSource::Image images[] = {{StringView(path), file.view()}};
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>(images)};
  NvMaxwellVprReport report;
  CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &source, rig.gpu.arena, &report) == NvMaxwellStatus::Ok);
  CHECK(report.applies && report.needed && report.ran && !report.locked);
  CHECK_EQ(report.boot.mailbox0, 0u);
  CHECK_EQ(rig.starts, 1);
  CHECK(!rig.locked);
  // The unit's own query (so the file is read only when needed), then the Falcon unit's before and after the run.
  CHECK_EQ(rig.gpu.bar.writes_to(0x100cd0).size(), 3u);
  for (const auto& v : rig.model->violations()) printf("  violation: %s\n", v.c_str());
  CHECK(rig.model->violations().empty());
  // Unlocked now: nothing is read or run (an empty source would fail).
  MemoryFirmwareSource empty{ArrayView<const MemoryFirmwareSource::Image>()};
  CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &empty, rig.gpu.arena, &report) == NvMaxwellStatus::Ok);
  CHECK(report.applies && !report.needed && !report.ran && !report.locked);
  CHECK_EQ(rig.starts, 1);
}

void test_failures() {
  const File file = scrubber();
  const MemoryFirmwareSource::Image images[] = {{StringView("nvidia/gp104/nvdec/scrubber.bin"), file.view()}};
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>(images)};
  NvMaxwellVprReport report;
  {
    // No file (another chip's name does not count), or no source.
    Rig rig(0x134);
    const MemoryFirmwareSource::Image other[] = {{StringView("nvidia/gp106/nvdec/scrubber.bin"), file.view()}};
    MemoryFirmwareSource wrong{ArrayView<const MemoryFirmwareSource::Image>(other)};
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &wrong, rig.gpu.arena, &report) ==
          NvMaxwellStatus::NoFirmware);
    CHECK(report.needed && !report.ran && report.locked);
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), nullptr, rig.gpu.arena, &report) ==
          NvMaxwellStatus::NoFirmware);
    CHECK_EQ(rig.starts, 0);
  }
  {
    // A file cut short, and one with its magic flipped: BadFirmware, nothing run.
    Rig rig(0x134);
    File cut = scrubber();
    cut.bytes.resize(0x300);
    const MemoryFirmwareSource::Image short_images[] = {{StringView("nvidia/gp104/nvdec/scrubber.bin"), cut.view()}};
    MemoryFirmwareSource short_source{ArrayView<const MemoryFirmwareSource::Image>(short_images)};
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &short_source, rig.gpu.arena, &report) ==
          NvMaxwellStatus::BadFirmware);
    File flipped = scrubber();
    flipped.bytes[0] ^= 0x01;
    const MemoryFirmwareSource::Image flip_images[] = {{StringView("nvidia/gp104/nvdec/scrubber.bin"), flipped.view()}};
    MemoryFirmwareSource flip_source{ArrayView<const MemoryFirmwareSource::Image>(flip_images)};
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &flip_source, rig.gpu.arena, &report) ==
          NvMaxwellStatus::BadFirmware);
    CHECK(report.locked && !report.ran);
    CHECK_EQ(rig.starts, 0);
  }
  {
    // The scrubber ends with another mailbox 0; or with 0 but VPR still locked.
    Rig rig(0x134);
    rig.mailbox = 0x0bad0001;
    rig.unlock = false;
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &source, rig.gpu.arena, &report) ==
          NvMaxwellStatus::FirmwareError);
    CHECK(report.ran && report.locked);
    CHECK_EQ(report.boot.mailbox0, 0x0bad0001u);
    rig.mailbox = 0;
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &source, rig.gpu.arena, &report) ==
          NvMaxwellStatus::FirmwareError);
    CHECK(report.ran && report.locked);
  }
  {
    // No NVDEC in the PTOP list, or one without its falcon base: nothing touched.
    Rig rig(0x134);
    NvMaxwellFifoInfo none = engines_with_nvdec();
    none.engine_count = 1;
    rig.gpu.bar.clear_log();
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, none, &source, rig.gpu.arena, &report) == NvMaxwellStatus::BadArgument);
    NvMaxwellFifoInfo nobase = engines_with_nvdec();
    nobase.engines[1].falcon_base = 0;
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, nobase, &source, rig.gpu.arena, &report) == NvMaxwellStatus::BadArgument);
    CHECK(rig.gpu.bar.writes().empty());
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, none, &source, rig.gpu.arena, nullptr) == NvMaxwellStatus::BadArgument);
  }
  {
    // A lost GPU at the query.
    Rig rig(0x134);
    rig.gpu.bar.define(0x100cd0).on_read([](uint64_t) -> uint64_t { return 0xffffffffu; });
    CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &source, rig.gpu.arena, &report) ==
          NvMaxwellStatus::DeviceLost);
    CHECK(!report.ran);
  }
  {
    // Chips without the scrubber: nothing touched, Ok.
    for (uint16_t chipset : {0x117, 0x124, 0x12b, 0x130, 0x13b}) {
      Rig rig(chipset);
      rig.gpu.bar.clear_log();
      CHECK(nvmaxwell_vpr_scrub(rig.c, rig.gpu.bar, rig.gpu.time, engines_with_nvdec(), &source, rig.gpu.arena, &report) == NvMaxwellStatus::Ok);
      CHECK(!report.applies && !report.ran && !report.locked);
      CHECK(rig.gpu.bar.accesses().empty());
    }
  }
}

void test_status_map() {
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::Ok) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::Timeout) == NvMaxwellStatus::Timeout);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::BadImage) == NvMaxwellStatus::BadFirmware);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::NoSignature) == NvMaxwellStatus::BadFirmware);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::NoFirmware) == NvMaxwellStatus::NoFirmware);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::FirmwareError) == NvMaxwellStatus::FirmwareError);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::PrivBlocked) == NvMaxwellStatus::PrivError);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::DeviceLost) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::OutOfMemory) == NvMaxwellStatus::OutOfMemory);
  CHECK(nvmaxwell_from_falcon(NvFalconStatus::Unsupported) == NvMaxwellStatus::Unsupported);
}

}  // namespace

int main() {
  run_ok(0x134, "nvidia/gp104/nvdec/scrubber.bin");   // GP104
  run_ok(0x138, "nvidia/gp108/nvdec/scrubber.bin");   // GP108
  test_failures();
  test_status_map();
  return nvmaxtest::report("NvMaxwellVprTest");
}
